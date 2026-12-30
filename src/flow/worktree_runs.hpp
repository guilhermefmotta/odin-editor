// The runs in a worktree of their own ("Run in a worktree", docs/plans/multitasking.md B3e) as Odin keeps
// them, so a worktree whose changes were neither applied nor discarded is never forgotten (a restart, a
// chat closed): <config>/worktrees/runs.json
//   { "version": 1, "runs": [ { "name": "bot-d1-1765..", "top": "/cfg/worktrees/bot-d1-1765..",
//     "path": "<top>/api" (the caller's subfolder), "base": "<commit>", "cwd": "/dev/repo/api",
//     "caller": "<session key>", "workspace": "<id>", "bot": "Maestro", "task": "...",
//     "state": "running|ready|applied|discarded|kept", "files": ["a.txt"], "created": 1765.., "ref": "refs/odin/worktrees/..",
//     "kind": "|flow|lane", "group": "<fan-out>", "engine": "codex", "pid": 123 } ] }
// Several workspaces may share the folder: each run is its own worktree (its own name), only the caller's
// workspace's runs are listed in its Worktrees sheet first.
//
// Pure (no files, no git): unit-tested in tests/unit_flows.cpp. The editor's side: flow/flow_worktree.cpp.
#pragma once

#include "core/json.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ed::flow::wtruns {

enum class State { Running, Ready, Applied, Discarded, Kept };

struct Run {
	std::string name;      // the worktree's folder name (unique: "bot-<delegation>-<time>")
	std::string id;        // the delegation of this editor run ("" after a restart)
	std::string top, path; // the worktree's top, the folder the bot worked in (a subfolder of it in a monorepo)
	std::string base;      // the commit it started from
	std::string cwd;       // the caller's folder (where its changes apply)
	std::string caller, workspace, bot, task;
	State state = State::Running;
	std::vector<std::string> files; // what it changed (relative to the repository's top)
	int64_t created = 0;
	std::string ref;       // discarded / retired: where its changes are kept ("" nothing kept)
	// who did the work (the review's ledger attributes what Apply writes to them, not to the editor):
	// the session that ran it and its bot's id
	std::string session, teammate;
	// what it is: "" a fork or a delegation, "flow" a branch of a flow's fan-out, "lane" one engine of a chat
	std::string kind;
	std::string group;     // the runs made together (a fan-out's id: compared, the rest discarded in one go)
	std::string engine;    // a lane's or a branch's engine
	int64_t pid = 0;       // the editor process it runs in (0 once it ended)
	bool operator==(const Run&) const = default;
};

struct Registry {
	std::vector<Run> runs; // oldest first
	Run* find(std::string_view name);
	const Run* find(std::string_view name) const;
	bool operator==(const Registry&) const = default;
};

std::string_view state_name(State s); // "running", "ready", "applied", "discarded", "kept"
std::optional<State> state_of(std::string_view name);
// the run joins, or replaces the one of its name
void upsert(Registry& reg, Run run);
// runs whose worktree is still there to act on (running, ready, kept), the workspace's first then the newest
std::vector<const Run*> open_runs(const Registry& reg, std::string_view workspace = {});
// the runs of one fan-out, oldest first
std::vector<const Run*> group_runs(const Registry& reg, std::string_view group);
// Two windows write one file: what goes in it. `base`: what this window read or wrote last, `mine`: what it has
// now, `disk`: what the file holds. A run this window changed (or took out) since `base` is as it has it; any other
// is as the file has it.
Registry merge(const Registry& base, const Registry& mine, const Registry& disk);
// applied / discarded runs older than `max_age_ms` leave the list (their worktrees are gone); a
// discarded run whose changes are still kept under its ref stays (the ref's retention removes it)
size_t prune(Registry& reg, int64_t now, int64_t max_age_ms = 7LL * 24 * 3600 * 1000);
// the retention of the refs kept for discarded runs: `refs` (name, its time in seconds) of one repository;
// those older than `keep_days`, and those past the newest `keep_max`, are the ones to delete
struct KeptRef {
	std::string name;
	int64_t time = 0;
};
std::vector<std::string> refs_to_prune(std::vector<KeptRef> refs, int64_t now_s, int keep_days, int keep_max);
// the discarded runs whose changes are kept under a ref (the Worktrees sheet's KEPT COPIES), the newest first
std::vector<const Run*> kept_runs(const Registry& reg);
// the ref a retired worktree's changes are kept under
std::string keep_ref(std::string_view name);
// a worktree's folder name for a delegation: "bot-d3-1765960000000" (safe characters only)
std::string worktree_name(std::string_view delegation, int64_t now);
// the card's line of a finished run: "🌿 Its changes (2 files) wait in its worktree, not in your folder yet: `…`" + its actions
std::string ready_line(const Run& run, size_t files);
// a patch's files (its "diff --git a/x b/x" headers, the b side)
std::vector<std::string> patch_files(std::string_view patch);
// an isolated run is asked for: the setting ("ask" / "always" / "never"), the folder is a git one, the
// user chose it (the menu's Run in a Worktree), the message names a file the chat is editing (ask: the user is asked)
enum class Isolate { No, Yes, Ask };
Isolate isolate_choice(std::string_view setting, bool git, bool chosen, bool overlap);

Json to_json(const Registry& reg);
// a run that was running is "kept" (its bot is gone, its worktree waits for the user), unless `alive` says the
// process it runs in still is (another window of Odin)
std::optional<Registry> parse(std::string_view text, const std::function<bool(int64_t pid)>& alive = nullptr);

} // namespace ed::flow::wtruns
