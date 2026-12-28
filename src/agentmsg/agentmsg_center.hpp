// Agent-to-agent messages and per-teammate queues in the editor (docs/flows.md, "Agent messages &
// queues"): the router (agentmsg/messages) with a host on the real sessions — a message goes into
// the target teammate's running session as a turn; a queued task starts through flow's delegation
// path (FlowCenter's `delegate`: the teammate's own engine and model, a background session with the
// approval cards, the approval rules and the inbox) — and the UI around it: the MCP tools' handlers,
// the thread cards in the chats ("Revi → Backend: …"), the Queue view (the Agents Board's Queue tab:
// a group per teammate, drag to reorder, pause / resume / cancel / reassign / archive), the queue
// counts in TEAM and the Background panel's Queue button.
#pragma once

#include "agentmsg/messages.hpp"
#include "app/module.hpp"
#include "core/ipc.hpp"
#include "core/raven.hpp"
#include "core/rich_list.hpp"

#include <Raven.h>

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace ed {

class AgentMessages : public Module {
public:
	explicit AgentMessages(EditorApp& app);
	~AgentMessages() override;
	void init() override;
	// [agents] queue_concurrency and the other limits changed (Settings): applied now, what waits may start
	void limits_changed();
	void shutdown() override;

	// the MCP tools (app/editor_bridge): true when `method` is one of them (answered through reply)
	bool dispatch(const std::string& method, const Json& params, ipc::Server::Reply reply);

	// the Queue view, built into `parent` once (the Agents Board's Queue tab)
	void build_view(Rid parent);
	// the Board on its Queue tab, showing one teammate's queue ("" every one)
	void open_queue(const std::string& teammate = {});
	// a teammate's unfinished tasks (TEAM's badges, the Background panel's button)
	size_t pending(const std::string& teammate) const;
	size_t pending_total() const;
	// listeners: the queues or the messages changed (TEAM, Background repaint their counts)
	void listen(std::function<void()> fn) { listeners_.push_back(std::move(fn)); }

	agentmsg::Router& router() { return *router_; }
	// tests / screenshots: "demo" (queues and a thread card), "queue[:teammate]", "select:<id>", "act:<id>:<action>", "dump"
	void test(const std::string& what);

private:
	class AppHost;
	friend class AppHost;

	void changed();
	void render_thread(const std::string& thread);
	void fill();
	void act(const std::string& id, const std::string& action);
	void reassign_menu(const std::string& id);
	void filter_menu();
	void add_task();
	void on_reorder(int from, int to);
	void schedule_pump();

	std::unique_ptr<AppHost> host_;
	std::unique_ptr<agentmsg::Router> router_;
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
	std::vector<std::function<void()>> listeners_;
	Timer pump_timer_, refresh_timer_;
	// the Queue view
	Rid root_ = R_INVALID_ID, summary_ = R_INVALID_ID, filter_btn_ = R_INVALID_ID, pause_btn_ = R_INVALID_ID, menu_ = R_INVALID_ID;
	std::unique_ptr<RichList> list_;
	std::string filter_; // a teammate ("" every one)
	std::vector<std::function<void()>> menu_actions_;
};

} // namespace ed
