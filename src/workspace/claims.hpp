// Live file claims (soft locks) and the bots at work per folder: what lets two bots in one folder
// (the same workspace, two workspaces sharing it, two windows) see each other before they write.
//
// A claim is set automatically when a bot's edit tool is about to run (Claude Code: a PreToolUse
// hook the editor answers; ACP engines: their permission request; every engine: the tool call
// itself, after the fact, when nothing asked first). It names the file, the session, its bot, its
// workspace and the window (process) that holds it. It goes when the session's turn ends, it stops
// or its window dies; a claim not refreshed for kStaleMs (a window that froze, a crash the pid check
// cannot see) counts no more.
//
// What happens when a bot is about to edit a file another session claims is the overlap setting
// ([agents] overlap): warn (it goes on; both bots are told at their next turn), ask (the permission
// card says who edits it), hold (the edit waits until the other one is done, at most kHoldMaxMs),
// off; "auto" (the default) holds the bots' own runs (delegations, direct @bot runs, flow steps,
// queued tasks, routines, parallel forks) and warns in the user's sessions.
//
// "Runners" are the sessions at work, per folder, for the per-folder limit ([agents] max_per_folder:
// bots at once in one folder): a delegation / flow step / queued task over it waits, its reason shown.
//
// Kept in <config>/claims/<folder key>.json, one file per folder (a file's folder: its git
// repository, else the folder holding it; a session's: its repository, else its folder), written
// under <same>.lock with the change ledgers' discipline (read again, merged with what this window
// changed since it last read it, written):
//   { "version": 1, "folder": "/dev/api",
//     "claims": [ { "path": "/dev/api/a.go", "session": "1765-1", "bot": "revi", "name": "Revi",
//                   "workspace": "w2", "tool": "toolu_1", "pid": 4242, "since": 1765.., "heartbeat": 1765.. } ],
//     "running": [ { "session": "1765-1", "bot": "revi", "name": "Revi", "workspace": "w2", "pid": 4242,
//                    "since": 1765.., "heartbeat": 1765.., "user": false } ] }
//
// Pure (no files, no UI): unit-tested in tests/unit_claims.cpp. The editor's side: workspace/claims_center.
#pragma once

#include "core/json.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ed::claims {

constexpr int64_t kStaleMs = 120'000;   // a claim / runner not refreshed for this long counts no more
constexpr int64_t kHoldMaxMs = 120'000; // a held edit goes on after this long, with a note
constexpr int kDefaultPerFolder = 3;    // [agents] max_per_folder

enum class Overlap { Off, Warn, Ask, Hold };

struct Claim {
	std::string path;      // absolute, '/' separators
	std::string session;   // the session's key
	std::string bot;       // its bot's id ("" a plain session)
	std::string name;      // shown: "Revi", "Maestro"
	std::string workspace; // its workspace's id
	std::string tool;      // the tool call that claimed it
	int64_t pid = 0;       // the window (process) that holds it
	int64_t since = 0, heartbeat = 0; // ms since the epoch
	bool operator==(const Claim&) const = default;
};

struct Runner {
	std::string session, bot, name, workspace;
	int64_t pid = 0;
	int64_t since = 0, heartbeat = 0;
	bool user = false; // a session of the user's (counted, never held)
	bool operator==(const Runner&) const = default;
};

struct Table {
	std::string folder; // the folder the file is for (shown)
	std::vector<Claim> claims;
	std::vector<Runner> running;
	bool operator==(const Table&) const = default;
	bool empty() const { return claims.empty() && running.empty(); }
};

// ---- the setting ----
std::string_view overlap_name(Overlap overlap); // "off", "warn", "ask", "hold"
// "off" / "warn" / "ask" / "hold" ("serialize" too); nullopt anything else ("auto")
std::optional<Overlap> overlap_of(std::string_view name);
// what applies to a session: the setting, or for "auto" hold for a bot's own run and warn for the user's session
Overlap effective(std::string_view setting, bool bot_run);

// ---- claims ----
// still counts at `now`: refreshed lately and its window alive (`alive`: nullptr, every pid is)
using Alive = std::function<bool(int64_t pid)>;
bool fresh(int64_t heartbeat, int64_t pid, int64_t now, const Alive& alive);
// `claim` sets (path, session) or refreshes it (its heartbeat, tool); true when the table changed
bool claim(Table& table, Claim claim);
// the other sessions holding `path` now (fresh), oldest first
std::vector<Claim> holders(const Table& table, std::string_view path, std::string_view except_session, int64_t now, const Alive& alive = {});
// the session's claims go (its turn ended, it stopped); how many did
size_t release(Table& table, std::string_view session);
// one claim goes
bool release_path(Table& table, std::string_view path, std::string_view session);
// what does not count any more goes (stale, its window gone); how many did
size_t prune(Table& table, int64_t now, const Alive& alive = {});
// every claim / runner of `session` refreshed at `now`; true when one was
bool heartbeat(Table& table, std::string_view session, int64_t now);

// ---- runners (the per-folder limit) ----
bool run(Table& table, Runner runner); // set or refreshed
bool stop(Table& table, std::string_view session);
// the sessions at work in the folder now (fresh), but `except`
std::vector<Runner> runners(const Table& table, int64_t now, std::string_view except = {}, const Alive& alive = {});

// A table two windows may write (each keeps it in memory, the disk has the last write): the
// claims / runners `mine` changed since `base` (as this window last read or wrote it) are mine
// (added, changed, gone); every other one is as `disk` has it now.
Table merge(const Table& base, const Table& mine, const Table& disk);

// ---- shown ----
// "api.go" (the name), "src/api.go" when `root` holds it
std::string short_path(std::string_view path, std::string_view root = {});
// the line on a held bot's card: "waiting: Revi is editing api.go"
std::string waiting_line(std::string_view holder, std::string_view file);
// the note a bot gets at its next turn: "shared.txt is also being edited by Fixo (session Lint) since 11:04"
std::string overlap_note(const Claim& other, std::string_view file, std::string_view session_title, std::string_view clock);
// the queue's reason: "3 bots already at work in api"
std::string folder_full_line(size_t count, std::string_view folder);

// the file name of a folder's table: 16 hex digits of its path key
std::string file_name(std::string_view folder);

Json to_json(const Table& table);
std::optional<Table> parse(std::string_view text);

} // namespace ed::claims
