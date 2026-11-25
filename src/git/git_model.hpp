// Git data and the parsers of git's machine-readable output. No interface here:
// the parsers are pure functions of text (port of git/manager.odin and the
// conflict parsing of git_dialog.odin).
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ed::gitmodel {

enum class EntryKind { Ordinary, Renamed, Unmerged, Untracked, Ignored };

struct StatusEntry {
	std::string path;      // relative to the repository root, '/' separators
	std::string orig_path; // renames: the path before
	EntryKind kind = EntryKind::Ordinary;
	char index = '.';    // X of "XY": '.' unchanged, 'M', 'A', 'D', 'R', 'C', 'T', 'U'
	char worktree = '.'; // Y of "XY"

	bool staged() const { return kind != EntryKind::Untracked && kind != EntryKind::Unmerged && index != '.'; }
	bool modified() const { return kind != EntryKind::Untracked && kind != EntryKind::Unmerged && worktree != '.'; }
	bool conflicted() const { return kind == EntryKind::Unmerged; }
	bool untracked() const { return kind == EntryKind::Untracked; }
	// the letter of the explorer badge: 'C' conflict, 'U' untracked, 'A' added, 'D' deleted, 'M' modified
	char badge() const;
};

struct RepoStatus {
	std::string branch;   // "main", "(detached)" or "" outside a repository
	std::string upstream; // "origin/main" or ""
	int ahead = 0, behind = 0;
	std::vector<StatusEntry> entries;

	int count_conflicts() const;
	int count_staged() const;
};

// `git status --porcelain=v2 --branch -z`
RepoStatus parse_status_v2(std::string_view output);

struct Commit {
	std::string hash, author, when, subject;
};
// `git log --pretty=format:%h%x1f%an%x1f%ar%x1f%s%x1e`
std::vector<Commit> parse_log(std::string_view output);

struct Branch {
	std::string name;
	bool current = false;
	bool remote = false;
};
// `git for-each-ref --format=%(refname)%x1f%(HEAD)`
std::vector<Branch> parse_branches(std::string_view output);

// A conflict between "<<<<<<<" and ">>>>>>>" (diff3 base sections are skipped).
struct ConflictBlock {
	size_t start = 0, end = 0; // byte range in the file, markers included
	int line = 0;              // 0-based line of "<<<<<<<"
	std::string ours_label, theirs_label;
	std::vector<std::string> ours, theirs;
	std::vector<std::string> base; // diff3 / zdiff3 ("|||||||"): the common ancestor's lines
	bool has_base = false;
};
std::vector<ConflictBlock> parse_conflicts(std::string_view content);

enum class Resolution { None, Ours, Theirs, Both, Base };
// The file with every block replaced by its resolution (blocks left at None keep their markers).
std::string resolve_conflicts(std::string_view content, const std::vector<ConflictBlock>& blocks,
	const std::vector<Resolution>& resolutions, std::string_view newline);

struct BlameLine {
	std::string hash, author, date, summary;
};
// `git blame --porcelain -L n,n`
std::optional<BlameLine> parse_blame_line(std::string_view output);

// ---- operations in progress (merge, rebase, cherry-pick, revert) ----

// What an unmerged entry is ("both modified", "deleted by them"...), from its XY (UU, AA, DU...).
std::string conflict_kind(const StatusEntry& entry);
// one side deleted the file (DU, UD, DD): no markers to resolve, keep or delete it
bool conflict_is_deletion(const StatusEntry& entry);

struct Operation {
	enum class Kind { None, Merge, Rebase, CherryPick, Revert };
	Kind kind = Kind::None;
	std::string incoming;  // what comes in: "develop" (merge), the onto branch (rebase), "a1b2c3d" (pick)
	std::string head_name; // the branch being rebased ("feature/x")
	std::string head_sha;  // MERGE_HEAD / CHERRY_PICK_HEAD / REVERT_HEAD, rebase "onto"
	int step = 0, total = 0; // rebase: commit n of m
	std::string message;     // MERGE_MSG (the commit message git prepared)
	bool active() const { return kind != Kind::None; }
};
// From the files in the repository's git folder; `read(name)` gives a file's text
// ("MERGE_HEAD", "rebase-merge/msgnum"...) or nothing when it does not exist.
Operation detect_operation(const std::function<std::optional<std::string>(std::string_view name)>& read);
// "Merge branch 'develop' into feature/x" -> "develop" (also remote-tracking branches, tags, commits)
std::string merge_source(std::string_view merge_msg);
// "Merging develop → feature/x · 3 conflicts", "Rebasing feature/x onto develop · 2/5 · resolved"
std::string describe_operation(const Operation& op, std::string_view branch, int conflicts);
// the verb of its Continue / Abort buttons: "merge", "rebase", "cherry-pick", "revert"
const char* operation_verb(Operation::Kind kind);

// ---- history graph ----

struct GraphCommit {
	std::string hash, short_hash, refs, author, when, subject;
	std::vector<std::string> parents;
};
// `git log --pretty=format:%H%x1f%P%x1f%h%x1f%D%x1f%an%x1f%ar%x1f%s%x1e`
std::vector<GraphCommit> parse_graph_log(std::string_view output);

// One row of the drawn graph: the lanes are columns; a lane holds the commit
// it waits for. `top` are the lanes entering the row, `bottom` those leaving it.
struct GraphEdge {
	int from_lane = 0, to_lane = 0; // from the top / the dot (from_lane -1) to the bottom
	int color = 0;
};
struct GraphRow {
	int lane = 0;                  // column of the commit's dot
	int color = 0;                 // its color index
	int width = 1;                 // lanes used in the row
	std::vector<GraphEdge> upper;  // top edge to the middle (to_lane: lane at the middle; the dot's lane for merges into it)
	std::vector<GraphEdge> lower;  // middle to the bottom edge (from_lane -1: starts at the dot)
};
// Lays out the lanes of commits in the order of `git log --date-order`.
std::vector<GraphRow> layout_graph(const std::vector<GraphCommit>& commits);

// ---- stashes and tags ----

struct Stash {
	std::string ref, message, when; // ref: "stash@{0}"
};
// `git stash list --format=%gd%x1f%gs%x1f%cr`
std::vector<Stash> parse_stashes(std::string_view output);

struct Tag {
	std::string name, subject, when;
	bool annotated = false;
};
// `git for-each-ref refs/tags --sort=-creatordate --format=%(refname:short)%1f%(objecttype)%1f%(subject)%1f%(creatordate:relative)`
std::vector<Tag> parse_tags(std::string_view output);

// ---- blame of a whole file ----

struct BlameEntry {
	std::string hash;      // full; all zeros: not committed yet
	std::string author, summary;
	long long time = 0;    // author time, seconds since 1970
};
struct FileBlame {
	std::vector<BlameEntry> commits; // distinct commits
	std::vector<uint32_t> line_commit; // per final line (0-based): index into `commits`
};
// `git blame --porcelain` (whole file)
FileBlame parse_blame(std::string_view output);

} // namespace ed::gitmodel
