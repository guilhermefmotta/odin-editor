// The activity hub (docs/plans/multitasking.md B0, B1a, B1b): the editor's one activity model
// (activity/activity_model), fed by every source of bot work across ALL workspaces, and what shows it:
// the title bar's pill ("◆ 2  ● 3  ✓ 1"), the Activity modal (Mod+Alt+A), the Dock badge.
//
// Sources, each updated incrementally (only what said it changed is read again):
//   - sessions (every AgentView: the user's sessions, and the background ones that delegated bots,
//     direct @bot runs, flow steps and routines run in): Sessions calls touch(key) when a session
//     changed, attention(key) when it asks or ended a turn, closed(key) when its view went. A touched
//     session's prompts are read once (its blocks); a 1 s tick re-reads only the cheap signals (state,
//     stalled, paused) of the open sessions and re-scans a session only when its state moved.
//   - the asks no session block shows: MCP request_approval (inbox), MCP ask_user (editor_bridge),
//     requests deferred while their workspace is not shown (workspace_changes): set_asks(source, ...).
//   - two writers in conflict on one file (workspace/workspace_changes' conflicts(), B3c): a NeedsYou
//     item per file ("needs you: conflict"), Open = Compare Writers, gone once resolved.
//   - queued work: the orchestrator's launches waiting for a slot ([flows] max_parallel), the bots'
//     queues (agentmsg): re-listed when sessions / queues say something changed (small lists).
//
// Its kind: a background session's origin ("routine": Routine; "flow": the orchestrator tells a
// direct @bot run, a delegation, a flow step), else the user's Session. Its workspace: the session's
// (Sessions::workspace_of_session). Its face: the bot it runs as (team). Its engine / model: what the
// session actually runs on (AgentSession::engine_id / model), so a silent fallback shows.
//
// Done-unread: a turn that ended while its session was not shown (not the visible tab of a pane, or
// the window inactive) is unread until it is shown ≥ 1 s or marked read; a failed turn (an error
// result, a process that died mid-turn, not a Stop) is an Error the same way. Both kept in
// <config>/activity.json (SeenStore) so they survive restarts; a finished-unread session whose tab is
// closed still shows (its record), Enter reopens it. Delegations and flow steps report to their caller
// (its chat shows the report), so their end is not "unread" of their own.
//
// API for the other milestones (M3 / M4 / M7): model() (of_workspace, of_session, counts,
// subscribe), item_of(key), counts(ws), act(id, action), mark_read(key).
#pragma once

#include "activity/activity_model.hpp"
#include "app/module.hpp"
#include "core/raven.hpp"

#include <Raven.h>

#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace ed {

namespace session {
class AgentView;
}
class ActivityModal;

class ActivityHub : public Module {
public:
	explicit ActivityHub(EditorApp& app);
	~ActivityHub() override;
	void init() override;
	void shutdown() override;

	// ---- reading ----
	activity::Model& model() { return model_; }
	const activity::Model& model() const { return model_; }
	// the item a session is (nullptr: none, or not known yet)
	const activity::Item* item_of(const std::string& session_key) const { return model_.of_session(session_key); }
	// "" every workspace
	activity::Counts counts(const std::string& workspace = {}) const { return model_.counts(workspace); }
	// the changes not applied yet go in now (a reader that must agree with what just happened)
	void flush();

	// ---- sources ----
	// a session changed (its record, its stream): read again on the next flush (coalesced)
	void touch(const std::string& session_key);
	// its view went (closed, its workspace closed): an unread end stays as its record's item
	void closed(const std::string& session_key);
	// asks of a source no session block shows ("mcp-approval", "ask-user", "deferred"): how many per session
	void set_asks(const std::string& source, const std::map<std::string, int>& per_session);
	// queues / flows changed: queued items listed again (coalesced)
	void sources_changed();

	// ---- acting ----
	// "allow" / "deny" (its first prompt), "stop", "read", "open" (jump: its workspace, its tab, the
	// card that waits); false when it does not apply to that item
	bool act(const std::string& id, const std::string& action);
	void mark_read(const std::string& session_key);
	void open_modal();
	bool modal_open() const;

	// tests (EDITOR_RUN activity:...): "dump", "open", "close", "act:<n>:<allow|deny|stop|read|open>"
	// (n: the row in the modal's order, 0-based), "pill" (the pill's text), "flush"
	void test(const std::string& what);

private:
	struct Track {
		bool busy = false;        // a turn ran at the last look
		int state = -1;           // AgentSession::State at the last look
		activity::State shown = activity::State::Idle;
		int64_t since = 0;        // when `shown` began
		std::vector<activity::Prompt> prompts;
		std::string said;         // its last words in the last turn
		std::string error;        // the last turn's error (an Error block)
		std::vector<std::string> bots; // the items of the bots it runs now (its Agent calls): "<key>#bot:<task>"
	};
	void schedule();
	void tick();
	void update_session(session::AgentView& v, bool scan);
	void update_record(const std::string& key); // a closed session that still has news
	void list_queued();
	void list_conflicts(); // two writers in conflict (workspace_changes): "conflict:<ws>:<path>" items
	void apply_shell(); // the pill, the Dock badge
	void load_seen();
	void save_seen();
	bool visible(const session::AgentView& v) const;
	std::set<std::string> visible_keys() const;

	activity::Model model_;
	activity::SeenStore seen_;
	std::map<std::string, Track> tracks_;
	std::set<std::string> dirty_;
	bool sources_dirty_ = true, all_dirty_ = true, conflicts_dirty_ = true;
	bool seen_loaded_pending_ = false; // the closed sessions with news: listed once WORKSPACES is ready
	std::map<std::string, std::map<std::string, int>> asks_; // source -> session -> count
	std::string looking_;    // the session shown now (seen once shown 1 s)
	int64_t looking_since_ = 0;
	std::string badge_;      // the Dock badge set last
	std::string pill_;       // the pill's text set last
	Timer flush_timer_, tick_timer_, save_timer_;
	std::unique_ptr<ActivityModal> modal_;
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
	Rid pill_button_ = R_INVALID_ID;
};

} // namespace ed
