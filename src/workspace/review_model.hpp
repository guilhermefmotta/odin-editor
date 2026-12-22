// The pure parts of a workspace's review (workspace/workspace_review): where a changed file sits
// (its service: the top folder under the workspace's root, "api/", "web/"), the list's filters
// (who changed it, a text on its path), a hunk undone in a text (no git: baselines are the
// ledger's, in folders that are no repository too), and the review's comments to the bots, as the
// one message each session gets.
//
// No files, no UI: unit-tested in tests/unit_review.cpp.
#pragma once

#include "git/diff_model.hpp"
#include "workspace/change_ledger.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ed::wsreview {

// ---- where a file is ----

struct Place {
	std::string rel;     // shown: "api/src/a.ts" (the root's name first when the workspace has several)
	std::string service; // its group: "api" (one root: the top folder under it; several: the root's name)
	std::string root;    // the workspace root holding it ("" outside them)
};
// `path` absolute, '/' separators; `roots` the workspace's folders (the same form)
Place place_of(std::string_view path, const std::vector<std::string>& roots);

// ---- filters ----

enum class Who {
	All,
	Bots,     // an AI session's edit tools
	Commands, // a session's shell commands
	Me,       // the editor (saves, new files...) and the changes the user added to the workspace
	Session,  // one session's (Filter::session)
};
struct Filter {
	Who who = Who::All;
	std::string session; // Who::Session
	std::string text;    // words that must all be in the shown path (any case)
	bool active() const { return who != Who::All || !text.empty(); }
};
bool matches(const wsledger::Entry& entry, std::string_view rel, const Filter& filter);

// ---- revert ----

// `text` (the file now) with hunk `hunk` of `diff` (its baseline -> `text`, one file) undone: the
// hunk's new lines put back to its old ones. nullopt when `text` no longer holds them where the
// hunk says (the file changed since the diff was made).
std::optional<std::string> revert_hunk(std::string_view text, const diffmodel::Diff& diff, int hunk);

// ---- revert, when other workspaces changed the same file ----
//
// Workspaces sharing a folder may each have changed one file. A revert in one of them puts back
// only its own changes: the parts another workspace changed after this one began (that one's
// view: its baseline -> the file now) stay. A part both changed is refused (named), never undone.

// The 3-way combination of two edits of `base`: `ours` and `theirs` lined up on it (lines with
// their ends, so a final newline is a change too); a part both changed differently (or next to
// each other) is a conflict and takes `theirs` when `conflict_theirs`, else `ours`.
struct Combined {
	std::string text;
	int conflicts = 0;
	bool theirs_kept = false; // a part only `theirs` changed went in
};
Combined combine(std::string_view base, std::string_view ours, std::string_view theirs, bool conflict_theirs);

// another workspace's change to the file
struct OtherChange {
	std::string name;                // the workspace's name (for messages)
	std::optional<std::string> base; // its baseline (nullopt: the file did not exist then)
	bool known = true;               // false: no baseline kept (too big, binary, a command outside git)
};
// the other workspace's change may hold parts of this one's: it changed the file after this one
// began (its last change at or after this one's first). One whose last change came before is in
// this one's baseline already (a plain revert keeps it).
bool overlaps_in_time(const wsledger::Entry& mine, const wsledger::Entry& other);

struct SharedRevert {
	std::string text;                // what the file becomes
	bool any = false;                // something changed (text != now)
	bool whole = false;              // all that was asked (text == target)
	std::vector<std::string> kept;   // workspaces whose own changes were kept (each once)
	std::vector<std::string> refused; // workspaces whose changes overlap what was asked: those parts not reverted
};
// `target`: what a plain revert would make of `now` (the baseline, or `now` with a hunk undone)
SharedRevert revert_shared(std::string_view now, std::string_view target, const std::vector<OtherChange>& others);

// Whose each hunk of this workspace's diff (its baseline -> `now`) is, as revert_shared sees it: ""
// this workspace's own (or a part both changed: refused on revert, counted here), else the name of
// the other workspace whose change it is entirely (reverting it here would put back nothing: their
// work is kept). The review dims those, leaves them out of its counts, never reverts them.
std::vector<std::string> hunk_owners(std::string_view now, const diffmodel::Diff& diff, const std::vector<OtherChange>& others);

// Another workspace's baseline after the file went from `now` to `after` (a revert made elsewhere):
// the same edit applied to it where it applies, so its view (baseline -> file) still shows only its
// own changes. Parts it cannot take stay as they were.
std::string rebase(std::string_view base, std::string_view now, std::string_view after);

// ---- comments to the bots ----

struct Comment {
	std::string path;     // absolute
	std::string rel;      // shown (Place::rel)
	int from = 0, to = 0; // the lines in the file now (1-based, inclusive); 0: only removed lines
	int old_from = 0, old_to = 0; // the lines in the baseline (removed lines only)
	std::vector<std::string> lines; // the diff lines quoted, their sign first ("+x", "-y", " z")
	std::string text;     // what the user wrote
	std::string session;  // the session that changed the file (the one it goes to); "" none known
	int anchor = -1;      // the diff line it hangs under (the last line of the selection)
};
// a comment on lines [from, to] of `diff` (indices of diff.lines, a file's): its ranges and quoted
// lines (headers left out; a hunk header alone: its whole hunk)
Comment comment_on(const diffmodel::Diff& diff, int from, int to);
// "api/a.ts:12-14", "api/a.ts:7", "api/a.ts (removed lines 5-6 of the original)"
std::string where(const Comment& comment);
// the comments as one message to a bot: each one's place, its quoted diff lines, the text
std::string message(const std::vector<Comment>& comments, std::string_view workspace);
// the comments by the session they go to, in the order of their first one; `fallback` for those
// with no session (the editor's changes): the workspace's session in front
std::vector<std::pair<std::string, std::vector<Comment>>> by_session(const std::vector<Comment>& comments, const std::string& fallback);

// "3/10 reviewed"
std::string progress(size_t viewed, size_t total);

} // namespace ed::wsreview
