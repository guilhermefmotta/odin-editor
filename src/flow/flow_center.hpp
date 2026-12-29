// Multi-engine orchestration in the editor (docs/flows.md): the orchestrator (flow/orchestrator)
// with a host that runs REAL sessions — each delegated teammate / flow step is a background session
// (session/sessions' start_background) on its own engine and model, so it gets the approval
// cards, the approval rules, the inbox, usage-limit auto-resume and stall detection like any session
// — and the UI around it: the MCP tools' handlers (delegate, delegation_*, run_flow), the delegated
// teammate's bubble in the caller's chat, the Flow tab of the Agents Board (flow/flow_view), the
// fan-out comparison sheet, "Flows: Run…", "/flow <name> <task>".
#pragma once

#include "app/module.hpp"
#include "core/ipc.hpp"
#include "core/raven.hpp"
#include "flow/flow_view.hpp"
#include "flow/orchestrator.hpp"
#include "session/direct_route.hpp"

#include <Raven.h>

#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace ed {

class ModalPanel;
namespace session {
class Conversation;
class ChatView;
} // namespace session

class FlowCenter : public Module {
public:
	explicit FlowCenter(EditorApp& app);
	~FlowCenter() override;
	void init() override;
	void shutdown() override;

	// the MCP tools (src/app/editor_bridge): true when `method` is one of them (answered through reply)
	bool dispatch(const std::string& method, const Json& params, ipc::Server::Reply reply);

	// ---- a message sent straight to bots from a chat ("@frontend fix x": session/direct_route) ----
	// Each bot runs the task as a delegation of that chat's session, routed by the editor (never through
	// the session's model, no workflow stage): its live card and its report in that chat, its prompts
	// there, the bot's own engine / model / persona, in the session's folder and workspace. The bot's
	// earlier session of this chat is continued (resumed) unless the target is fresh ("@frontend!") or it is
	// still at work. The session's model is told of it before its next message (AgentSession's notes).
	struct DirectSend {
		std::string session;                     // the chat it was typed in
		struct Item {
			session::DirectTarget target;
			std::string task;    // its part of the message (its context blocks too)
			std::string context; // a message to several: the whole message, the others' parts (coordination_context)
		};
		std::vector<Item> items;                 // one per bot, all started at once
		std::vector<std::string> files;          // what it attached, as files the bots read (absolute)
	};
	// the delegations started (one per bot that could start; why the others could not in `errors`)
	std::vector<std::string> direct(const DirectSend& send, std::vector<std::string>& errors);
	// the bot's session of a chat's direct messages ("" none)
	std::string direct_session(const std::string& session, const std::string& bot) const;
	// a delegation's card in a chat (task id "dlg-<id>"): stopped / its session opened; false when not one
	bool stop_card(const std::string& task_id);
	// "Send to Review" of a finished direct run's report: its changes and report to the workflow's reviewer
	// (a stage named review / revisão / QA), else to the chat's own agent (Maestro) as a message; only when clicked
	bool send_to_review(const std::string& id);
	bool open_card(const std::string& task_id);

	// ---- a parallel run of a chat ("Run in parallel", session/fork; flow/flow_fork.cpp) ----
	// A delegation of the chat to its own bot, engine and model (the chat's, not the bot's settings), in its
	// folder and workspace, told what the chat is doing (`context`: session::fork_context). Its card in the
	// chat, the per-folder limit (it waits in the queue with its reason), the file claims (a bot's run:
	// held under "auto"), the Activity; the chat's next turn hears how it ended (never mid-turn).
	struct ForkSend {
		std::string session;            // the chat
		std::string task;               // the message
		std::string context;            // what the fork is told of the chat
		std::vector<std::string> files; // what it attached, as files to read (absolute)
	};
	// its delegation id ("" with `error`)
	std::string fork(const ForkSend& send, std::string& error);
	// a fork's answer, for "Merge into this chat" ("" not one, or not done); `task` its message
	std::string fork_answer(const std::string& id, std::string* task = nullptr) const;

	// the Flow tab of the Agents Board: built into `parent` once
	void build_view(Rid parent);
	// the Flow tab shows this session's graph ("" the session in front)
	void show_session(const std::string& key);
	// "Open flow" (a session's header): the Board on its Flow tab
	void open(const std::string& key);
	bool has_graph(const std::string& key);
	// "Flows: Run…" (a picker of the flows, then the task); `preset`: "<flow> <task>" (the chat's /flow)
	void run_from_palette();
	// /flow <name> <task> typed in a session's composer: true when it ran (or said why not)
	bool run_from_chat(const std::string& session, const std::string& args);
	// every flow: the project's (.odin/flows), the user's (<config>/flows), the templates
	std::vector<flow::Loaded> flows();
	flow::Orchestrator& orchestrator() { return *orch_; }
	// tests / screenshots: "demo" (a 5-node flow with a loop and a fan-out in the Flow tab), "select:<id>", "dump"
	void test(const std::string& what);
	// the chat card of a prompt that waits in `key` (a delegated session: its card in the caller's
	// chat; `agent_id`: the prompt of that agent of the session), opened and scrolled to; false: none
	bool jump_to_prompt(const std::string& key, const std::string& agent_id = {});
	// a delegated session whose caller's chat is open: the caller lists it (its bubble, its Background
	// card "on Antigravity · …", its prompts), so it is not listed a second time as a session of its own
	bool shown_in_caller(const std::string& key);
	// tests: a flow or delegation ran and none runs any more ("flowwait:<s>" in EDITOR_RUN waits for it)
	bool test_idle() { return auto_seen_busy_ && !busy_now(); }
	// the engine's models (as its sessions listed them, cached in <config>/models.json; `refresh`: asked again)
	std::vector<flow::ModelOption> models_of(const std::string& engine, bool refresh = false);
	// how asking the engine for its models goes: `loading` while a probe runs, `error` when it could not
	// (not installed, not logged in, it stopped or did not answer); both clear once it listed them
	struct ModelsState {
		bool loading = false;
		std::string error;
	};
	ModelsState models_state(const std::string& engine) const;
	// told (on the UI thread) when an engine's models or their state changed
	void on_models(std::function<void(const std::string& engine)> fn) { models_listeners_.push_back(std::move(fn)); }

private:
	class AppHost;
	friend class AppHost;
	struct Running; // a launched node and its session

	void graph_changed(const std::string& session);
	void refresh_view();
	// the team strip's bots (Maestro first), again when the team changes
	void push_team();
	void show_node(const std::string& id);
	void node_action(const std::string& action);
	bool node_waits_for_prompt(const flow::Node& n);
	void tick();
	void watch_activity();
	void mirror(const std::string& id, const std::string& what, const std::string& text);
	// a flow step's bubble in the caller's chat: "started", "ended" / "failed" with its report
	void mirror_step(const Running& r, const std::string& what, const std::string& text);
	int mirror_seq_ = 0;
	// a launched session's prompts as cards in its caller's chat (session::sync_forwarded); `ended`: the rest expire
	void sync_prompts(const std::string& key, bool ended = false);
	void open_choice(const flow::Choice& choice, std::function<void(int)> pick);
	void ask_task(const flow::FlowSpec& spec);
	std::string start_flow(const flow::FlowSpec& spec, const std::string& input, const std::string& session, std::string& error);
	std::string session_for_flow();
	void session_menu();

	std::unique_ptr<AppHost> host_;
	std::unique_ptr<flow::Orchestrator> orch_;
	// the direct messages at work (by delegation id) and each chat's bot sessions ("<chat>\n<bot>" -> its key)
	struct DirectRun {
		std::string caller, bot, task;
		bool review = false; // a "Send to Review" run: its own report offers no review
	};
	std::map<std::string, DirectRun> direct_runs_;
	std::map<std::string, std::string> direct_sessions_;
	void direct_done(const std::string& id, const flow::Delegation& d);
	// the parallel runs of chats (by delegation id): the chat, the message
	struct ForkRun {
		std::string caller, task;
	};
	std::map<std::string, ForkRun> fork_runs_;
	void fork_done(const std::string& id, const flow::Delegation& d);
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
	// the Flow tab
	Rid root_ = R_INVALID_ID, summary_label_ = R_INVALID_ID, session_btn_ = R_INVALID_ID;
	Rid detail_title_ = R_INVALID_ID, detail_face_ = R_INVALID_ID, menu_ = R_INVALID_ID;
	std::vector<Rid> detail_buttons_;
	std::unique_ptr<FlowGraphView> view_;
	std::unique_ptr<session::Conversation> detail_conv_;
	std::unique_ptr<session::ChatView> detail_;
	std::set<std::string> detail_open_; // "<session>\n<node>": the report's details opened there
	std::string shown_session_, shown_node_;
	uint64_t shown_revision_ = UINT64_MAX;
	uint32_t revision_ = 0;
	Timer tick_timer_, refresh_timer_, activity_timer_;
	// tests ("flow:auto"): every prompt answered "allow" a few seconds after it shows (the caller's card
	// of a delegated teammate first), and whether a run / delegation was seen and all are over
	Timer auto_timer_;
	bool auto_seen_busy_ = false;
	bool busy_now();
	std::vector<std::function<void()>> menu_actions_;
	// the fan-out comparison sheet
	std::unique_ptr<ModalPanel> choice_modal_;
	std::vector<std::unique_ptr<session::Conversation>> choice_convs_;
	std::vector<std::unique_ptr<session::ChatView>> choice_views_;
	std::function<void(int)> choice_pick_;
	// what the activity of each session showed last (its side tasks, for the graph)
	std::map<std::string, std::map<std::string, int>> seen_tasks_;
	// a long wait of the MCP server (delegation_wait / flow_wait) answered when it ends or times out
	struct Waiter {
		std::string id;
		bool flow = false;
		ipc::Server::Reply reply;
		std::unique_ptr<Timer> timer;
	};
	std::vector<std::shared_ptr<Waiter>> waiters_;
	std::map<std::string, std::vector<flow::ModelOption>> models_;
	bool models_loaded_ = false;
	bool team_listening_ = false; // the team strip follows the team (listened to once)
	std::map<std::string, ModelsState> models_states_;
	std::vector<std::function<void(const std::string&)>> models_listeners_;
	void models_changed(const std::string& engine);
};

} // namespace ed
