// The editor's side of the live file claims (workspace/claims): bots in one folder see each other
// before they write, in every workspace and window that shares it.
//
//  - Set automatically before an edit tool runs, on every engine: Claude Code's PreToolUse hook and
//    another engine's permission request for an edit reach gate() (session/agent_session's tool gate);
//    an edit no engine asked about (an ACP agent in an auto mode) is claimed when its tool call shows.
//  - Overlap ([agents] overlap, Settings › AI › Parallel work): warn / ask / hold / off, "auto" holding
//    the bots' own runs and warning in the user's sessions. A held edit waits (its answer deferred)
//    until the other session lets the file go or kHoldMaxMs pass; its bot's card says
//    "waiting: Revi is editing api.go" (the Bots Board, a delegation's bubble in its caller's chat).
//  - Released when the session's turn ends, it stops or its process goes; a window that dies leaves
//    claims the others drop (its pid gone, or no heartbeat for kStaleMs).
//  - The per-folder limit ([agents] max_per_folder): the sessions at work per folder (every window's),
//    folder_wait() tells the orchestrator whether a bot's run may start there now and why not.
//  - MCP tools for bots: claims_list (who edits what, before a long edit), claim_files (reserve).
//  - EDITOR_RUN "claims:dump" (every claim, runner and held edit, on stderr).
//
// A small API the Activity views read (held(), waiting_reason(), on_changed).
#pragma once

#include "app/module.hpp"
#include "core/ipc.hpp"
#include "core/raven.hpp"
#include "workspace/claims.hpp"

#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace ed {

namespace engine {
struct Event;
}
namespace session {
class AgentSession;
}

class ClaimsCenter : public Module {
public:
	explicit ClaimsCenter(EditorApp& app);
	~ClaimsCenter() override;
	void init() override;
	void shutdown() override;

	// ---- what the views read ----
	// an edit held for another session's claim
	struct Held {
		std::string session, path, holder, holder_session, reason;
		int64_t since = 0; // ms since the epoch
	};
	std::vector<Held> held() const;
	// the line on a session's card while one of its edits waits: "waiting: Revi is editing api.go" ("" none)
	std::string waiting_reason(const std::string& session) const;
	// every claim that counts now, in every folder (every window's)
	std::vector<claims::Claim> all();
	// the other sessions editing `path` now (their claim held: their turn not over), every window's
	// and workspace's: a write by `except` now overlaps theirs (workspace/workspace_changes' conflicts)
	std::vector<claims::Claim> others_on(const std::string& path, const std::string& except);
	// told on the UI thread when claims, runners or held edits changed (debounced)
	void on_changed(std::function<void()> listener) { listeners_.push_back(std::move(listener)); }

	// ---- the per-folder limit ----
	// "" a bot may start in `cwd` now, else why not ("3 bots already at work in api"); `except` not counted
	// (sessions waiting on a delegation of theirs: they lend their place to it)
	std::string folder_wait(const std::string& cwd, const std::vector<std::string>& except = {});
	// a bot's session started there (counted at once, before its first turn shows)
	void starting(const std::string& session, const std::string& cwd);
	int max_per_folder() const;

	// ---- bots (MCP) ----
	// claims_list, claim_files; false: not one of these
	bool dispatch(const std::string& method, const Json& params, ipc::Server::Reply reply);

	// EDITOR_RUN "claims:dump", "claims:claim:<session>:<path>" (a claim as another session, tests), "claims:release:<session>"
	void test(const std::string& what);

private:
	struct Hold {
		std::string session, path, anchor, tool, holder, holder_session, holder_name;
		int64_t since = 0;
		bool landing = false; // only until the other's write is on disk (then both are merged), a few seconds
		std::function<void(bool timed_out)> go; // claims the file and lets the edit go
		std::shared_ptr<bool> alive;            // the session's (it went: nothing to answer)
	};
	// the gate of session/agent_session (an edit about to run)
	void gate(session::AgentSession& s, const std::string& tool, const Json& input, const std::string& tool_use_id,
		std::function<void(int kind, std::string why)> answer);
	void on_event(const session::AgentSession& s, const engine::Event& e);
	// an edit's tool call seen (claimed when nothing asked before it ran; overlaps told)
	void tool_seen(const session::AgentSession& s, const std::string& name, const Json& input, const std::string& id);
	// an edit's call no gate came for (it ran without asking): claimed now, overlaps told
	void settle(const std::string& session, const std::string& path);
	struct Seen {
		std::string session, path;
		int64_t at = 0;
	};
	std::map<std::string, Seen> seen_;  // session + '\n' + tool id -> an edit's call seen, no gate yet
	std::set<std::string> gated_ids_;    // session + '\n' + tool id: the gate came for it
	Timer seen_timer_;
	std::string tool_path(const session::AgentSession& s, const Json& input) const;
	// the folder whose table holds a file's claims / a session's runner
	std::string anchor_of_file(const std::string& path);
	std::string anchor_of_folder(const std::string& folder);
	// the table of a folder as the disk has it now (stale entries left out)
	claims::Table read(const std::string& anchor);
	// read, changed by `edit` (true: changed), written, under the folder's lock
	void update(const std::string& anchor, const std::function<bool(claims::Table&)>& edit);
	std::filesystem::path dir() const;
	// who a session is, for its claims
	struct Who {
		std::string bot, name, workspace, title;
		bool bot_run = false;
	};
	Who who(const std::string& session) const;
	void claim(const session::AgentSession& s, const std::string& path, const std::string& tool);
	void release(const std::string& session);
	// Compare Writers on `path` (the toasts' Compare)
	void compare(const std::string& path);
	// both sessions told at their next turn (warn)
	void warn(const session::AgentSession& s, const claims::Claim& other, const std::string& path);
	// held edits whose file is free now (or waited long enough) go on
	void pump_holds();
	// this window's sessions at work as runners; claims of sessions not at work any more released;
	// heartbeats; the stale entries of the folders this window uses dropped
	void sweep();
	void changed();
	std::string clock(int64_t ms) const;

	std::vector<Hold> holds_;
	std::map<std::string, std::set<std::string>> claimed_; // session -> the folders (anchors) holding its claims
	std::map<std::string, std::string> running_;            // session -> the folder its runner is in
	std::map<std::string, int64_t> started_;                // session -> when starting() counted it (ms)
	std::map<std::string, std::string> anchors_;            // a folder -> its anchor (cache)
	std::set<std::string> warned_;                          // session + '\n' + path: told once per turn
	std::vector<std::function<void()>> listeners_;
	Timer hold_timer_, sweep_timer_, notify_timer_;
	int64_t last_heartbeat_ = 0;
	int64_t pid_ = 0;
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace ed
