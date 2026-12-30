// AI plugins on the running editor (plugin_ai.hpp): the AiPort of the app (the sessions, the chat's @bot
// routing through FlowCenter::direct, the bots' queues through the agent-message router, the orchestrator's
// `delegate`, the activity hub, the run-time MCP tools), the plugin host's ai.* requests, the activity events.
#include "plugins/plugin_ai.hpp"

#include "activity/activity_hub.hpp"
#include "agentmsg/agentmsg_center.hpp"
#include "app/editor_app.hpp"
#include "core/files.hpp"
#include "core/raven.hpp"
#include "core/ui_kit.hpp"
#include "engine/engine.hpp"
#include "flow/flow_center.hpp"
#include "mcp/mcp_server.hpp"
#include "mcp/tool_registry.hpp"
#include "plugins/host_client.hpp"
#include "plugins/manifest.hpp"
#include "session/agent_session.hpp"
#include "session/agent_view.hpp"
#include "session/sessions.hpp"
#include "team/team.hpp"
#include "team/teammate.hpp"
#include "workspace/workspace.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <format>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace ed::plugins {

namespace {

// ---- the app as PluginAi sees it ----
class AppPort final : public AiPort {
public:
	explicit AppPort(EditorApp& app) : app_(app) {}

	std::vector<session::BotRef> bots() override {
		std::vector<session::BotRef> out;
		for (const team::Teammate& t : app_.team().members())
			if (t.enabled && !t.orchestrator && !t.id.empty()) out.push_back({ t.id, t.name });
		return out;
	}

	bool session_known(const std::string& session) override {
		return app_.sessions().session_view(session) != nullptr || app_.sessions().find_record(session) != nullptr;
	}

	std::set<std::string> reserved_tools() override {
		if (reserved_.empty()) {
			const Json list = mcp::Server::tools();
			for (const Json& t : list["tools"].items()) reserved_.insert(t["name"].as_string());
		}
		return reserved_;
	}

	std::string publish_tool(const AiTool& tool) override {
		mcp::Tool t;
		t.name = tool.name;
		t.owner = tool.plugin;
		t.definition = mcp_definition(tool);
		t.handler = [&app = app_, name = tool.name](const Json& arguments, const Json& context, mcp::ToolReply reply) {
			Json p = Json::object({ { "tool", name }, { "arguments", arguments }, { "cwd", context["cwd"] } });
			// who calls: its session, bot and engine (ids only)
			const std::string key = app.sessions().resolve_session(context["session"].as_string(), fs::path(context["cwd"].as_string()));
			if (!key.empty()) {
				p.set("session", key);
				if (const session::SessionRecord* r = app.sessions().find_record(key)) {
					p.set("bot", r->agent.empty() ? app.team().maestro().id : app.team().who(r->agent).id);
					p.set("engine", r->engine.empty() ? engine::Registry::get().default_id() : r->engine);
				}
			}
			AiCenter::of(app).ai().call_tool(p, [reply = std::move(reply)](Json response) { reply(response["result"]); });
		};
		std::string error;
		if (mcp::editor_tools().add(std::move(t), &error)) return {};
		return error.empty() ? "the tool " + tool.name + " was refused" : error;
	}

	void withdraw_tool(const std::string& name) override { mcp::editor_tools().remove(name); }

	void send(const std::string& plugin, const SendPlan& plan, Reply reply) override {
		switch (plan.route) {
		case SendPlan::Route::Session: return to_session(plan, std::move(reply));
		case SendPlan::Route::Direct: return direct(plugin, plan, std::move(reply));
		case SendPlan::Route::Bots: return to_bots(plugin, plan, std::move(reply));
		case SendPlan::Route::None: break;
		}
		reply(fail("nothing to send"));
	}

	void delegate(const Json& params, Reply reply) override {
		Json p = params;
		// no chat and no folder: the folder of the workspace shown (its newest session there is the caller,
		// as for a delegate call from a program outside the editor)
		if (p["session"].as_string().empty() && p["cwd"].as_string().empty()) p.set("cwd", files::generic(app_.workspace().current_root()));
		const bool handled = app_.flows().dispatch("delegate", p, [reply](Json response) {
			const Json& r = response["result"];
			if (response.has("error")) reply(fail(response["error"].as_string()));
			else if (r["is_error"].as_bool()) reply(fail(r["text"].as_string()));
			else reply(ok(Json::object({ { "id", r["id"].as_string() }, { "text", r["text"].as_string() } })));
		});
		if (!handled) reply(fail("delegations are not available"));
	}

	const activity::Model* activity() override {
		app_.activity().flush();
		return &app_.activity().model();
	}

private:
	void to_session(const SendPlan& plan, Reply reply) {
		session::AgentView* v = app_.sessions().session_view(plan.session);
		if (!v) {
			reply(fail(std::format("session {} is not open (only an open session takes a message)", plan.session)));
			return;
		}
		const auto state = v->session().state();
		if (state == session::AgentSession::State::Working || state == session::AgentSession::State::Waiting) {
			reply(fail(std::format("session {} is busy (a turn runs or waits for the user): send again once ai.activity says it is idle", plan.session)));
			return;
		}
		if (!v->session().send(plan.text)) {
			reply(fail(std::format("session {} did not take the message (its engine could not start)", plan.session)));
			return;
		}
		app_.activity().touch(plan.session);
		reply(ok(Json::object({ { "route", "session" }, { "session", plan.session } })));
	}

	// the chat's "@bot task" rules (session/agent_view_direct.cpp): shown as sent in that chat, each bot a
	// direct run of it (its card, its report there), a bot that asks first asked
	void direct(const std::string& plugin, const SendPlan& plan, Reply reply) {
		session::AgentView* v = app_.sessions().session_view(plan.session);
		if (!v) {
			reply(fail(std::format("session {} is not open (a message to @bot goes through an open chat)", plan.session)));
			return;
		}
		std::string asking, ids;
		for (const session::DirectTarget& t : plan.direct.bots) {
			ids += (ids.empty() ? "" : ",") + t.id;
			if (const team::Teammate* who = app_.team().find(t.id); who && who->ask_direct) asking += (asking.empty() ? "@" : ", @") + t.id;
		}
		if (!asking.empty() &&
			!confirm(app_.window(), "Send straight to the bot", std::format("The plugin {} sends this straight to {}. Send it?", plugin, asking))) {
			reply(fail("the user declined"));
			return;
		}
		v->session().add_local_user(plugin_marked(plugin, plan.original), {}, {}, ids);
		FlowCenter::DirectSend send;
		send.session = plan.session;
		for (size_t i = 0; i < plan.direct.bots.size(); ++i) {
			FlowCenter::DirectSend::Item item;
			item.target = plan.direct.bots[i];
			item.task = plan.direct.tasks[i];
			item.context = session::coordination_context(plan.original, plan.direct, plan.direct.bots[i].id);
			send.items.push_back(std::move(item));
		}
		send.files = plan.files;
		std::vector<std::string> errors;
		const std::vector<std::string> started = app_.flows().direct(send, errors);
		if (v->session().on_changed) v->session().on_changed();
		Json list = Json::array(), errs = Json::array();
		for (const std::string& id : started) list.push(id);
		for (const std::string& e : errors) errs.push(e);
		if (started.empty()) {
			std::string why;
			for (const std::string& e : errors) why += (why.empty() ? "" : "; ") + e;
			reply(fail("not sent: " + (why.empty() ? std::string("no bot could start") : why)));
			return;
		}
		reply(ok(Json::object({ { "route", "direct" }, { "session", plan.session }, { "delegations", std::move(list) }, { "errors", std::move(errs) } })));
	}

	// no chat: to the bot's running session, else its queue (agentmsg: its own engine and model), sent as the plugin
	void to_bots(const std::string& plugin, const SendPlan& plan, Reply reply) {
		Json sent = Json::array();
		std::string errors;
		const std::string cwd = files::generic(app_.workspace().current_root());
		for (const auto& [bot, text] : plan.bots) {
			std::string error;
			const auto s = app_.agentmsg().router().send({}, "plugin:" + plugin, bot, plugin_marked(plugin, text), plan.files, false, cwd, "default", error);
			if (!s) errors += (errors.empty() ? "" : "; ") + std::format("@{}: {}", bot, error);
			else sent.push(Json::object({ { "bot", bot }, { "message", s->id }, { "route", s->route }, { "session", s->session }, { "item", s->item } }));
		}
		if (sent.size() == 0) {
			reply(fail(errors.empty() ? std::string("nothing sent") : errors));
			return;
		}
		reply(ok(Json::object({ { "route", "bots" }, { "sent", std::move(sent) }, { "errors", errors } })));
	}

	EditorApp& app_;
	std::set<std::string> reserved_;
};

// ---- the plugin host as PluginAi sees it: HostClient, with a limit on how long a bot waits for a tool ----
class ClientLink final : public HostLink {
public:
	explicit ClientLink(EditorApp& app) : app_(app) {}

	void request(const std::string& method, const Json& params, std::function<void(std::optional<Json>, std::string)> done) override {
		const int id = ++next_;
		pending_[id] = { std::move(done), std::chrono::steady_clock::now() + kToolTimeout };
		if (!timer_.active()) timer_.start(1.0, true, [this] { expire(); });
		HostClient::of(app_).request(method, params, [this, id](bool ok, const Json& value) { // lives as long as the app
			if (ok) finish(id, value, {});
			else finish(id, std::nullopt, value.is_string() ? value.as_string() : value.dump());
		});
	}

	void notify(const std::string& method, const Json& params) override {
		if (method == "event") HostClient::of(app_).send_event(params["kind"].as_string(), params["data"], params["id"].as_string());
	}

private:
	static constexpr std::chrono::seconds kToolTimeout{ 120 };
	struct Pending {
		std::function<void(std::optional<Json>, std::string)> done;
		std::chrono::steady_clock::time_point deadline;
	};

	void finish(int id, std::optional<Json> value, std::string error) {
		const auto it = pending_.find(id);
		if (it == pending_.end()) return; // answered after its limit
		const auto done = std::move(it->second.done);
		pending_.erase(it);
		done(std::move(value), std::move(error));
	}

	void expire() {
		const auto now = std::chrono::steady_clock::now();
		std::vector<int> late;
		for (const auto& [id, p] : pending_)
			if (p.deadline <= now) late.push_back(id);
		for (const int id : late) finish(id, std::nullopt, std::format("no answer in {} s", kToolTimeout.count()));
		if (pending_.empty()) timer_.cancel();
	}

	EditorApp& app_;
	std::map<int, Pending> pending_;
	int next_ = 0;
	Timer timer_;
};

} // namespace

struct AiCenter::Impl {
	explicit Impl(EditorApp& a) : app(a), port(a), link(a), ai(port) {}
	EditorApp& app;
	AppPort port;
	ClientLink link;
	PluginAi ai;
	Timer activity_timer;
	int subscription = -1;
	uint64_t sent_revision = 0;

	// what each loaded plugin may do now (the host client is the authority: the user may take a grant back)
	void read_grants() {
		HostClient& host = HostClient::of(app);
		for (const std::string& id : host.loaded_ids()) ai.plugin_loaded(id, host.granted(id));
	}
};

AiCenter::AiCenter(EditorApp& app) : impl_(std::make_unique<Impl>(app)) {}
AiCenter::~AiCenter() = default;

AiCenter& AiCenter::of(EditorApp& app) {
	static AiCenter* c = new AiCenter(app); // lives as long as the app
	return *c;
}

PluginAi& AiCenter::ai() { return impl_->ai; }

void AiCenter::init() {
	Impl& m = *impl_; // lives as long as the app, as the host client and the activity model's listener do
	m.ai.set_host(&m.link);
	HostClient& host = HostClient::of(m.app);
	for (const char* method : { "ai.tools.register", "ai.tools.unregister", "ai.send", "ai.activity", "ai.delegate" }) {
		host.set_handler(method, [&m, &host, method](const std::string& plugin, const Json& params, HostClient::Reply reply) {
			m.ai.plugin_loaded(plugin, host.granted(plugin));
			m.ai.handle(plugin, method, params, [reply = std::move(reply)](Json response) {
				if (response.has("error")) reply(false, response["error"]);
				else reply(true, response["result"]);
			});
		});
	}
	host.on_forget([&m](const std::string& id) { m.ai.plugin_unloaded(id); });
	// the activity model changed: the plugins hear of it (coalesced, the counts only)
	m.subscription = m.app.activity().model().subscribe([&m, &host] {
		if (!host.running() || m.activity_timer.active()) return;
		m.activity_timer.start(0.3, false, [&m] {
			const uint64_t rev = m.app.activity().model().revision();
			if (rev == m.sent_revision) return;
			m.sent_revision = rev;
			m.read_grants();
			m.ai.activity_changed();
		});
	});
}

void AiCenter::test(const std::string& what) {
	Impl& m = *impl_;
	if (what.starts_with("load:") || what.starts_with("load-denied:")) {
		const bool denied = what.starts_with("load-denied:");
		const fs::path dir(what.substr(denied ? 12 : 5));
		std::string text;
		files::read(dir / kManifestFile, text);
		const ParseResult parsed = parse_manifest(text);
		if (!parsed.ok()) {
			std::fprintf(stderr, "pluginai: %s\n", parsed.errors.empty() ? "no manifest" : parsed.errors.front().c_str());
			return;
		}
		const Manifest* manifest = &*parsed.manifest;
		LoadSpec spec;
		spec.id = manifest->id;
		spec.name = manifest->name;
		spec.dir = dir;
		if (!manifest->main.empty()) spec.main = manifest->main;
		spec.granted = manifest->permissions;
		if (denied) std::erase(spec.granted, std::string(kAiPermission));
		HostClient::of(m.app).load(spec, [id = spec.id](bool ok, const std::string& e) {
			std::fprintf(stderr, "pluginai: loaded %s: %s\n", id.c_str(), ok ? "ok" : e.c_str());
		});
		return;
	}
	if (what.starts_with("unload:")) {
		HostClient::of(m.app).unload(what.substr(7));
		return;
	}
	if (what == "dump") {
		m.read_grants();
		std::string plugins;
		for (const std::string& p : m.ai.plugins()) plugins += (plugins.empty() ? "" : ",") + p + (m.ai.granted(p, kAiPermission) ? "+ai" : "");
		std::fprintf(stderr, "pluginai:dump plugins=%s tools=%zu host=%d\n", plugins.c_str(), m.ai.tools().size(), HostClient::of(m.app).running() ? 1 : 0);
		const Json published = mcp::editor_tools().dynamic_list();
		for (const Json& t : published["tools"].items()) std::fprintf(stderr, "pluginai:tool %s\n", t["name"].as_string().c_str());
		std::string bots;
		for (const team::Teammate& t : m.app.team().members())
			if (!t.plugin.empty()) bots += (bots.empty() ? "" : ",") + t.id + "<" + t.plugin;
		std::fprintf(stderr, "pluginai:bots %s\n", bots.c_str());
		return;
	}
	std::fprintf(stderr, "pluginai: unknown test %s\n", what.c_str());
}

} // namespace ed::plugins
