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
#include "flow/worktree_runs.hpp"
#include "session/direct_route.hpp"
#include "session/fork.hpp"

#include <Raven.h>

#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace ed {

class ModalPanel;
class RichList;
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
		bool isolate = false;           // "Run in a worktree" (B3e): a git worktree of its own (a git folder only)
	};
	// its delegation id ("" with `error`)
	std::string fork(const ForkSend& send, std::string& error);
	// a fork's answer, for "Merge into this chat" ("" not one, or not done); `task` its message
	std::string fork_answer(const std::string& id, std::string* task = nullptr) const;
	// the chat's parallel runs so far, oldest first (what a new fork is told of its siblings)
	std::vector<session::ForkInfo::Sibling> fork_siblings(const std::string& session) const;

	// ---- a run in a worktree of its own ("Run in a worktree", docs/plans/multitasking.md B3e; flow/flow_worktree.cpp) ----
	// Forks and delegations of a git folder may run in a git worktree Odin makes for them (<config>/worktrees),
	// shown as a place of the chat (add_place). At their end their changes wait there as a patch: the card's
	// Apply changes (git apply --check, then git apply: all or nothing, the user's work never overwritten) or
	// Discard (the worktree's changes kept under refs/odin/worktrees/<name>, then `git worktree remove`
	// without --force). Nothing is ever reset or forced: a worktree that cannot be removed safely is kept.
	// A folder that is no repository runs as usual, the file claims keep the bots apart.
	// The Worktrees sheet ("Bots: Worktrees…") lists the runs whose worktree is still there (a restart keeps
	// them: <config>/worktrees/runs.json, flow/worktree_runs), with the same actions and Open Folder.
	// `name`: the worktree's name (its card's links); "apply" / "diff" / "discard" / "open"; false: no such run
	bool worktree_action(const std::string& name, const std::string& action, bool confirmed = false);
	// More of them: "compare" (every run of its fan-out side by side), "rest" (the others of its fan-out discarded),
	// "undo" (an engine's applied changes taken out of the folder again), "restore" (a discarded run's worktree made
	// again from its kept copy).
	// ---- the engines of a chat, each in a worktree (session/agent_view_folders; flow/flow_lanes.cpp) ----
	struct LaneCopy {
		std::string engine, name, folder, top, repo; // its worktree: the run's name, where it works, its top, the repository
		std::string note;                            // what .worktreeinclude asked for and was not copied
	};
	// One worktree of `cwd` as it is now per engine, all or none (none: `error`); `done` on the UI thread. They are
	// the chat's from then on: once no engine of it holds one (AgentView::holds_copy: its turn ended, it was stopped, it
	// left, the chat was closed) its changes wait on a card, or it goes when it holds none.
	void lane_copies(const std::string& session, const std::string& cwd, const std::string& fanout, const std::vector<std::string>& engines,
		const std::string& task, std::function<void(const std::vector<LaneCopy>& copies, const std::string& error)> done);
	// a chat's saved conversation is shown: the cards of what ended without it (Odin closed in the middle)
	void lanes_shown(const std::string& session);
	// a folder is in a git repository (the option shows)
	static bool can_isolate(const std::string& folder);
	// whether a run of `cwd` goes in a worktree ([agents] worktree, the menu's choice, the message names a file
	// the chat is editing: "ask" asks); false when the user cancelled
	bool want_worktree(const std::string& cwd, bool chosen, const std::vector<std::string>& overlap);
	void open_worktrees();
	// the kept copies of discarded runs (refs/odin/worktrees/*) deleted, open runs' apart (asked first unless `confirmed`)
	void delete_kept_copies(bool confirmed);
	const flow::wtruns::Registry& worktree_runs() const { return wt_reg_; }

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
		std::vector<std::string> news; // what its siblings answered, not told yet (its session not up yet)
	};
	std::map<std::string, ForkRun> fork_runs_;
	void fork_done(const std::string& id, const flow::Delegation& d);
	// a fork's session ("" not launched yet)
	std::string fork_session(const std::string& id);
	// the news of a fork still at work, written into its turn (steer), else a note before its next message;
	// kept while its session is not up (the host's state hook tells it then)
	void fork_tell(const std::string& id);
	void fork_tell_all();
	int fork_news_seq_ = 0;
	// an isolated run: its worktree as a place of the chat when made, its card's actions when it ended
	void watch_worktree(const std::string& id);
	void worktree_made(const std::string& id, const std::string& path);
	void worktree_done(const std::string& id);
	void worktree_card(const std::string& name, const std::string& line);
	// an engine's or a flow branch's card (flow/flow_lanes.cpp): what became of it and what can be done, `more` under it
	void run_card(const flow::wtruns::Run& run, const std::string& more);
	std::string run_card_text(const flow::wtruns::Run& run);
	// `patch`: what Apply wrote (its ref is deleted when it keeps nothing more)
	void retire(const std::string& name, bool applied, const std::string& patch = {});
	// flow/flow_lanes.cpp: a run nobody works in any more: its changes read, its card (nothing changed: put away)
	void settle_run(const std::string& name);
	void sweep_lanes(); // the chats' engines in worktrees: who is done
	void compare_runs(const std::string& name);
	void discard_rest(const std::string& name, bool all, bool confirmed);
	void undo_run(const std::string& name, bool confirmed);
	void restore_run(const std::string& name);
	void tell_lanes(const std::string& name); // the chat's engines are told where its fan-out's changes are
	std::string lane_answer(const flow::wtruns::Run& run);
	void branch_made(const flow::BranchTree& tree);
	void branch_retired(const flow::BranchTree& tree, const std::string& applied);
	void branch_kept(const flow::BranchTree& tree);
	static std::filesystem::path undo_dir(const std::string& name);
	Timer lanes_timer_;
	flow::wtruns::Registry wt_saved_; // as this window read or wrote it last (two windows write one file)
	void load_worktrees();
	void save_worktrees();
	void fill_worktrees();
	flow::wtruns::Run* run_of_delegation(const std::string& id);
	flow::wtruns::Registry wt_reg_;
	bool wt_loaded_ = false;
	std::set<std::string> wt_busy_; // runs being applied / retired now
	std::set<std::string> wt_applying_; // of those, the ones being applied (one at a time in a folder)
	std::unique_ptr<ModalPanel> wt_modal_;
	std::unique_ptr<RichList> wt_list_;
	std::vector<std::string> wt_rows_;
	int wt_ask_answer_ = -1; // EDITOR_RUN flow:wt:ask:yes|no: the "Run in a Worktree?" dialog answered so (-1 asked)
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
