// What each workspace of WORKSPACES changed (its change ledger), so workspaces that share folders
// (the same ~/dev in two of them, each with its own AI sessions) each show only their own changes.
// The ledger is the source of truth, not git: ~/dev is no repository, many folders under it are
// none either.
//
// A ledger holds paths only (absolute, '/' separators), each with where the change came from and
// the file's BASELINE: its content before the workspace's first change to it, so it can be
// reviewed anywhere (a diff of the baseline and the file now). Baselines are kept by the store
// (workspace/workspace_changes) content-addressed and compressed, only for touched files; a file
// too big (kMaxBaseline) or binary records "changed" only (Base::None, `binary`).
//
// The sources, recorded by WorkspaceChanges:
//  - its AI sessions' edit tools (Edit / Write / MultiEdit / NotebookEdit; ACP diffs and writes):
//    the content before the write (the tool result's originalFile, else the file read when the
//    tool call arrived);
//  - its sessions' commands (Bash...): the files whose size / time moved while one ran (the
//    index's files under the session's folders, else its repositories' git status), baseline
//    from git HEAD in a repository, else none;
//  - the editor, while the workspace is the one shown: saves, new files, deletes, renames.
// An entry goes when the file is its baseline again (a revert), or on Forget. Marking it reviewed
// ("Viewed" in the review, workspace/workspace_review) keeps it: `viewed` holds the file's stamp then
// (stamp_of) and it reads as viewed only while the file is still that and no change came after.
//
// Kept in <config>/workspace-changes/<workspace id>.json:
//   { "version": 1, "files": [ { "path": "/dev/api/a.txt", "origin": "ai", "base": "blob",
//     "blob": "9f..", "first": 1765960000000, "last": 1765960100000, "session": "1765-1",
//     "viewed": "h:9f..", "viewed_at": 1765960200000, "writers": [ { "session": "1765-1", "bot": "maestro",
//     "first": 1765960000000, "last": 1765960100000 }, { "session": "1765-2", ... } ] } ] }
// ("viewed" / "viewed_at" / "writers" only when set: an older Odin reads the file as before, and drops them.)
// `session` stays the first writer (what an older Odin reads); `writers` holds EVERY session that
// wrote the file, in the order they first did (two bots on one file: both show in the review).
//
// Pure (no files, no UI): unit-tested in tests/unit_change_ledger.cpp.
#pragma once

#include "core/json.hpp"
#include "git/git_model.hpp"
#include "workspace/workspace_list.hpp"

#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ed::wsledger {

// baselines above this are not kept (the file is recorded as changed only)
constexpr size_t kMaxBaseline = 2u * 1024u * 1024u;

enum class Origin { Ai, Command, Editor, Claimed };
enum class Base {
	None,   // not known (a command changed a file outside git, a big or binary file)
	Absent, // the file did not exist: the workspace created it
	Blob,   // its content then: `blob`
};

// one session that wrote a file of the ledger
struct Writer {
	std::string session; // its key
	std::string bot;     // its bot's id when known ("" a plain session)
	int64_t first = 0, last = 0;
	std::string tool;    // its last tool call on the file
	std::string after;   // the file's content after its last write (a blob of the store, "" not kept)
	std::string before;  // the file as its last write found it (its tool's originalFile, else read when the tool began; "" not kept)
	bool operator==(const Writer&) const = default;
};

// Odin merged two writers' conflict by itself (workspace/conflict_resolver): who, from what, to what
struct Merge {
	std::string by;          // "auto" (a clean 3-way merge), "bot:<name>" (a resolver bot's, verified); "" none
	std::string a, b;        // the writers merged: A (the earlier), B (the file before the merge)
	std::string a_workspace; // A's workspace ("" this one)
	std::string before, result; // blobs: the file before the merge (B's write), the merged file
	bool operator==(const Merge&) const = default;
};

struct Entry {
	std::string path; // absolute, '/' separators
	Origin origin = Origin::Ai;
	Base base = Base::None;
	std::string blob;    // Base::Blob: the content's hash (hash_text)
	bool binary = false; // too big or binary: no baseline kept, "changed" only
	int64_t first = 0, last = 0; // ms since the epoch: the first change, the last one
	std::string session;  // the AI session that first changed it ("" the editor)
	std::string tool;     // the tool call whose baseline was read before its result came (it may correct it)
	std::string viewed;   // marked reviewed: the file's stamp then (stamp_of); "" not reviewed
	int64_t viewed_at = 0; // when (a change recorded after it resets it)
	std::vector<Writer> writers; // every AI session that wrote it, first one first (`session` is writers[0])
	std::string resolution; // two writers' conflict resolved (workspace/conflict_sheet): what was chosen ("" none)
	int64_t resolved_at = 0;
	// a second writer wrote it while another session was still editing it (its claim held: its turn
	// not over), in this workspace or another one sharing the folder (B3c): when, and who the other was
	int64_t conflict_at = 0;
	std::string conflict_with;      // the other session's key
	std::string conflict_workspace; // its workspace's id ("" this one)
	Merge merge; // Odin merged the conflict by itself (merge.by "" not)

	bool operator==(const Entry&) const = default;
};
// the sessions that wrote the entry, first one first (`session` alone for an entry with no writers list)
std::vector<std::string> writer_sessions(const Entry& entry);
// `session` is one of the entry's writers
bool written_by(const Entry& entry, std::string_view session);

struct Ledger {
	std::vector<Entry> files; // sorted by path

	Entry* find(std::string_view path);
	const Entry* find(std::string_view path) const;
	bool operator==(const Ledger&) const = default;
};

// a change to record
struct Change {
	std::string path;
	Origin origin = Origin::Ai;
	Base base = Base::None;
	std::string blob;
	bool binary = false;
	int64_t now = 0;
	std::string session, tool;
	std::string bot; // the session's bot ("" none known)
};
// The path joins the ledger with its baseline; already there: it keeps the baseline of the first
// change (only its time moves, and a "viewed" older than this change is reset), and a session that
// had not written it yet joins its writers. True when the ledger changed.
bool record(Ledger& ledger, const Change& change);
// the tool call `tool` that recorded `path` gives the content before it after all (its result's
// originalFile): the baseline it read is replaced. False when the entry is not that call's.
bool correct(Ledger& ledger, std::string_view path, std::string_view tool, Base base, std::string blob, bool binary);
// ---- two writers (workspace/conflict_model) ----

// `session`'s write of `path` left the file as blob `after` (its post-write snapshot); false when no
// such writer or already so
bool set_after(Ledger& ledger, std::string_view path, std::string_view session, std::string after);
// `session`'s last write of `path` found the file as blob `before`; false when no such writer or already so
bool set_before(Ledger& ledger, std::string_view path, std::string_view session, std::string before);
// the conflict of `path` merged by Odin (`merge`), resolved with `text` at `now`; false when no such entry
bool set_merge(Ledger& ledger, std::string_view path, Merge merge, std::string text, int64_t now);
// the merge undone (the file put back as B left it): the record goes, the conflict is open again from `now`
bool undo_merge(Ledger& ledger, std::string_view path, int64_t now);
// `session` out of the entry's writers (a resolver bot whose attempt was put back); false when not one
bool drop_writer(Ledger& ledger, std::string_view path, std::string_view session);
// the conflict of `path` resolved: what was chosen ("A: Maestro, B: Fixo; take A 1"), at `now`
bool set_resolution(Ledger& ledger, std::string_view path, std::string text, int64_t now);
// the two writers to compare: the latest writer (B, the file now) and the one before it with a
// snapshot (A); nullopt when there are not two such
std::optional<std::pair<Writer, Writer>> conflict_pair(const Entry& entry);
// `path` was written while `other_session` (of `other_workspace`, "" this one) was editing it too
// (overlapping turns): its entry is in conflict from `now` until resolved; false when no such entry
bool mark_conflict(Ledger& ledger, std::string_view path, std::string_view other_session, std::string_view other_workspace, int64_t now);
// marked in conflict and not resolved since
bool open_conflict(const Entry& entry);

// What Compare Writers may show as A, the user picking among them: every writer of the entry but B
// (`b_session`, the one whose write the file is now) with a post-write snapshot, then the writers of
// the same file in the other workspaces sharing the folder (their ledgers read, never written), the
// latest first. `preferred` (the entry's conflict_with) goes first when it is one of them.
struct Candidate {
	std::string workspace; // "" this one
	Writer writer;
};
struct OtherEntry {
	std::string workspace;
	const Entry* entry = nullptr;
};
std::vector<Candidate> compare_candidates(const Entry& entry, std::string_view b_session, const std::vector<OtherEntry>& others,
	std::string_view preferred = {});
// B: the entry's latest writer (nullopt: none)
std::optional<Writer> latest_writer(const Entry& entry);

// the path leaves the ledger (Forget, reviewed, back to its baseline)
bool forget(Ledger& ledger, std::string_view path);
// a folder deleted, renamed or taken out of the workspace: every path in it leaves the ledger (but those
// in a folder of `keep`: the workspace's other folders, one of them inside it); how many did
size_t forget_under(Ledger& ledger, std::string_view folder, const std::vector<std::string>& keep = {});
// ---- reviewed ("Viewed") ----

// what a file is now, to tell whether it changed since it was marked viewed: "h:<hash of its
// content>" when it was read, "m:<mtime>:<size>" when too big to read, "absent" when not there
std::string stamp_of(bool exists, std::string_view hash, int64_t mtime = 0, uint64_t size = 0);
// marked viewed as it is now (`stamp`), at `now`; false when not in the ledger or already so
bool set_viewed(Ledger& ledger, std::string_view path, std::string stamp, int64_t now);
// not viewed any more; false when it was not
bool clear_viewed(Ledger& ledger, std::string_view path);
// still viewed: marked, no change recorded after it, and the file is what it was then
bool is_viewed(const Entry& entry, std::string_view stamp_now);
// an entry put back as it was (an undone revert): replaces the one there; true when it changed
bool restore(Ledger& ledger, Entry entry);

// A ledger two windows may write (each keeps it in memory, the disk has the last write): the paths
// `mine` changed since `base` (the ledger as this window last read or wrote it) are mine (added,
// changed, gone); every other path is as `disk` has it now. Sorted by path.
Ledger merge(const Ledger& base, const Ledger& mine, const Ledger& disk);

// the blobs the entries refer to (the store deletes the others)
std::set<std::string> blobs(const Ledger& ledger);
// `path` is in the ledger, or is a folder holding a path of it ("dir/" as git lists an untracked folder)
bool covers(const Ledger& ledger, std::string_view path);

// The file now (`exists`, its content's hash) is its baseline again: the change is undone.
// A baseline not known is never "back".
bool back_to_baseline(const Entry& entry, bool exists, std::string_view hash_now);

// a 128-bit hash of a content, as 32 hex digits (content addressing of baselines)
std::string hash_text(std::string_view text);
// a content kept as a baseline only when not binary (a NUL in its first 8000 bytes) nor too big
bool keepable(std::string_view text);

// ---- isolation ----

// another workspace of the list shares a folder with `id` (the same, one inside the other)
bool shares_folder(const wslist::List& list, std::string_view id);
// the workspaces sharing a folder with `id`
std::vector<std::string> sharing(const wslist::List& list, std::string_view id);

// A repository's status split by the ledger: the workspace's own entries (and conflicts, which
// belong to everyone: a merge in progress) and the rest. `root`: the repository's (absolute, '/').
struct Split {
	std::vector<gitmodel::StatusEntry> mine, others;
};
Split split(std::string_view root, const std::vector<gitmodel::StatusEntry>& entries, const Ledger& ledger);

// ---- commands ----

// a file's size and modification time
struct Stamp {
	int64_t mtime = 0;
	uint64_t size = 0;
	bool operator==(const Stamp&) const = default;
};
using Stamps = std::unordered_map<std::string, Stamp>;
struct StampDiff {
	std::vector<std::string> changed, created, deleted; // sorted
	bool empty() const { return changed.empty() && created.empty() && deleted.empty(); }
};
// what moved between two snapshots of the same files
StampDiff diff(const Stamps& before, const Stamps& after);
// The paths a command of a workspace changed, from what moved while it ran ([start, end] ms):
// those another workspace recorded in that time were that one's (its session edited them
// meanwhile), not the command's.
std::vector<std::string> attribute(const std::vector<std::string>& moved, int64_t start, int64_t end,
	const std::vector<const Ledger*>& others);
// Commands of several workspaces running at once on the same folders each see the others' files move:
// a file is the command's that most likely wrote it. A command's span: [start, end] (end 0: still
// running), its workspace, its folders, its command line. Of the commands holding `path` in their
// folders and `mtime` (ms; < 0 not known: a file deleted, then any time) in their span: those whose
// command line names the file (its name: "sed -i x a.txt", "rm a.txt") when some do, then the one
// started last (the latest command at work in that folder when the file was written). Its workspace;
// "" none. Every command finishing computes the same answer (a running one counts as running on): one claims it.
struct Span {
	std::string workspace;
	int64_t start = 0, end = 0;
	std::vector<std::string> folders;
	std::string command;
};
std::string writer_of(std::string_view path, int64_t mtime, const std::vector<Span>& spans, int64_t slack = 1500);

// ---- shown ----

std::string_view origin_name(Origin origin); // "ai", "command", "editor", "claimed"
Origin origin_of(std::string_view name);
// "1 change", "3 changes" ("" none)
std::string changes_line(size_t count);

Json to_json(const Ledger& ledger);
std::optional<Ledger> parse(std::string_view text);

} // namespace ed::wsledger
