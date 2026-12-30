// The workspaces of a window (the WORKSPACES section): each one is a set of folders with its own
// editor tabs and its own AI sessions, and the window shows one of them at a time (the active
// one). Clicking another switches the window to it in place: its folders become the explorer's
// roots, its tabs come back, AI SESSIONS lists its sessions. Sessions of the other workspaces go
// on running in the background.
//
// Kept in <config>/workspaces.json:
//   { "version": 1, "active": "w1a2b3-1",
//     "workspaces": [ { "id": "w1a2b3-1", "name": "Workspace 1", "custom": false,
//                       "roots": ["/src/api", "/src/web"], "file": "",
//                       "sessions": ["1765960000-1", "h-abc"], "front": "h-abc", "used": 1765960000000,
//                       "stage": "done", "stage_from": "in-review", "pinned": true } ] }
// `sessions`: its AI session tabs (open when it was left), in order; `front`: the one in front
// ("" an editor tab was). A session record names its workspace (sessions.tsv "ws" line); an
// older record without one belongs to the workspace whose folders hold it, else the active one.
//
// Names: the user's (renamed), else "Workspace N" with the smallest N no other workspace has,
// given when it is made and kept.
//
// Pure (no files, no UI): unit-tested in tests/unit_workspaces.cpp.
#pragma once

#include "core/json.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ed::wslist {

struct Entry {
	std::string id;
	std::string name;        // "Workspace 2", "Payments"
	bool custom = false;     // the user named it
	std::vector<std::string> roots; // its folders ('/' separators), the first the primary one
	std::string file;        // its .ced-workspace file ("" none)
	std::vector<std::string> sessions; // its AI session tabs, in order
	std::string front;       // the session tab that was in front ("" an editor tab)
	int64_t used = 0;        // when a window last switched to it (ms since the epoch; 0 never / an older file)
	// the Workspace board (workspace/workspace_board): the column the user dragged it to ("todo",
	// "in-progress", "in-review", "done"; "" the derived one), the derived column it had then, pinned
	std::string stage, stage_from;
	bool pinned = false;
	std::string engine;      // the AI engine its new sessions start on, picked in New Workspace ("" the default one)
	int bots = -1;           // its bots under its WORKSPACES row: -1 the default (open when shown / needing you), 0 folded, 1 open

	bool operator==(const Entry&) const = default;
};

struct List {
	std::vector<Entry> items;
	std::string active; // "" none (a window without a workspace yet)

	Entry* find(std::string_view id);
	const Entry* find(std::string_view id) const;
	int index_of(std::string_view id) const; // -1 none
	Entry* active_entry() { return find(active); }
	const Entry* active_entry() const { return find(active); }
	bool operator==(const List&) const = default;
};

// "Workspace N": the smallest N >= 1 no name in `used` has
std::string default_name(const std::vector<std::string>& used);
// N of "Workspace N" (0: not such a name)
int default_number(std::string_view name);
// a name the user typed: one line, trimmed, control characters out, at most 60 bytes (cut on a character)
std::string clean_name(std::string_view text);
// the names the workspaces have, but `except`'s
std::vector<std::string> names(const List& list, std::string_view except = {});

// a path in the list's form (core/path_key normal()): '/' separators, no "\\?\" prefix, "C:" as "C:/",
// no trailing '/' (but the root's)
std::string normal(std::string_view path);
// `path` is `root` or inside it (core/path_key: '\\' or '/', a trailing '/', "\\?\"; case ignored for a
// Windows path ("C:\\dev\\x" is in "c:/dev"), and for every path on Windows and macOS)
bool path_in(std::string_view root, std::string_view path);
// the same folder, as path_in compares
bool same_path(std::string_view a, std::string_view b);
// same folders, same order
bool same_roots(const std::vector<std::string>& a, const std::vector<std::string>& b);

// an id no workspace of the list has ("w<ms in base 36>-<n>")
std::string new_id(const List& list, int64_t now_ms);
// a new workspace with these folders and the next free default name, put last; its id (not made active)
std::string add(List& list, const std::vector<std::string>& roots, int64_t now_ms);
// the user names it; "" back to a default name (the smallest free one). false: no such workspace
bool rename(List& list, std::string_view id, std::string_view text);
// out of the list; the active one gone: the next (else the previous) becomes active ("" none left)
bool remove(List& list, std::string_view id);
// a folder joins it (already there: false)
bool add_root(List& list, std::string_view id, std::string_view path);
// a folder leaves it (its last folder stays: false)
bool remove_root(List& list, std::string_view id, size_t index);

// A workspace's folders as the window opened them (`now`: the ones found), its stored ones that are
// missing on disk now (`exists` false: a drive not mounted, a folder moved away for a while) kept in
// their place: they come back when the folder does. A stored folder that exists but is not in `now`
// was removed by the user and goes.
std::vector<std::string> keep_missing(const std::vector<std::string>& stored, const std::vector<std::string>& now,
	const std::function<bool(const std::string&)>& exists);
// the stored folders missing on disk now
std::vector<std::string> missing_roots(const Entry& e, const std::function<bool(const std::string&)>& exists);

// the workspace with exactly these folders ("" none); several have them: the active one, else the one
// used last (`odin ~/dev` with two workspaces on ~/dev opens the one the user was in), else the first
std::string with_roots(const List& list, const std::vector<std::string>& roots);
// The workspace a folder belongs to: the one with the deepest folder holding `cwd`, else one of
// whose folders' repositories `repo` is (`repos_of`: an entry's repository roots; may be empty).
// The active one wins a tie. "" none.
using ReposOf = std::function<std::vector<std::string>(const Entry&)>;
std::string owner_of(const List& list, std::string_view cwd, std::string_view repo, const ReposOf& repos_of = {});

// Several workspaces may have the same folder, each with its own sessions: a session is PINNED to the
// workspace it was started or first opened in (its record names it: sessions.tsv "ws") and shows only
// there. One never opened in Odin (an engine's history, a terminal's) is pinned to none: each workspace
// holding its folder lists it apart ("From This Folder"), none owns it, and it is pinned to the one
// where it is opened.

// `e`'s folders hold the folder `cwd` (or its folders' repositories `repo`)
bool holds(const Entry& e, std::string_view cwd, std::string_view repo, const std::function<std::vector<std::string>(const Entry&)>& repos_of = {});

// Which workspace a session belongs to (or would, opened now): the one its record names (when it still
// exists), else the active one when its folders hold it, else the one whose folders hold it, else the
// active one (an older record, a session from elsewhere).
enum class Why { Named, Folder, Active };
struct Assignment {
	std::string id;
	Why why = Why::Active;
};
Assignment assign(const List& list, std::string_view named, std::string_view cwd, std::string_view repo, const ReposOf& repos_of = {});
// the record names a workspace that exists
bool pinned(const List& list, std::string_view named);
// A session of a workspace that was closed is archived: its record names "closed:<id>". It is listed
// in no workspace (not in another one's "From This Folder" either) and is resumed from the resume
// picker (opened, it is pinned again where it opens).
std::string archived(std::string_view id);
bool is_archived(std::string_view named);
// How the ACTIVE workspace lists a session: its own (pinned to it), from its folder (pinned to none,
// its folders hold it: listed apart), or not at all (another workspace's, even on the same folder).
enum class Listing { No, Own, Folder };
Listing listing(const List& list, std::string_view named, std::string_view cwd, std::string_view repo, const ReposOf& repos_of = {});

// a session opened or closed in a workspace: its tabs' list (no duplicates; a session belongs to one)
void add_session(List& list, std::string_view id, const std::string& key);
void remove_session(List& list, const std::string& key);

// a row's second line: its folders ("api", "api + 2 folders", "No folder")
std::string folders_line(const Entry& e);
// its AI sessions, open now: "" none, "1 session", "3 sessions · working", "2 sessions · needs you"
struct Activity {
	int sessions = 0, working = 0, waiting = 0, stuck = 0; // stuck: a session that looks stuck (session/stuck)
	bool operator==(const Activity&) const = default;
};
std::string sessions_line(const Activity& a);
// the start sheet's filter: every word of `query` fuzzy in its name and folders (core/fuzzy: fzf's
// matching and search syntax, smart case; "" matches all)
bool matches(const Entry& e, std::string_view query);

// workspaces.json as several windows keep it (each its list in memory; the file has the last write):
// the workspaces `mine` changed since `base` (the list as this window last read / wrote it) are
// mine (made, changed, closed); every other one as `disk` has it now (one made in another window
// stays, one closed there goes unless changed here). `mine`'s active one (each window shows its own).
List merge(const List& base, const List& mine, const List& disk);

Json to_json(const List& list);
// a list read back (a workspace without an id is dropped; an active id that is not there: the first)
std::optional<List> parse(std::string_view text);

} // namespace ed::wslist
