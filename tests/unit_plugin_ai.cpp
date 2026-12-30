// Unit tests of the AI plugins (src/plugins/plugin_ai, docs/plans/plugins.md P4): the plugin tools'
// registry (namespacing, names, collisions with other plugins and with Odin's own tools), the permission
// `ai:sessions` on every ai.* request, a bot's tool call forwarded to the plugin host and its content
// returned, ai.send's routes (the chat's @bot rules), ai.activity's payload, ai.delegate's params, the
// activity events, and `odin-editor --mcp` listing and
// forwarding the plugin tools (against a fake editor).
#include "plugins/plugin_ai.hpp"

#include "activity/activity_model.hpp"
#include "mcp/mcp_server.hpp"
#include "mcp/tool_registry.hpp"

#include <cstdio>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(condition)                                                                       \
	do {                                                                                       \
		++g_checks;                                                                            \
		if (!(condition)) {                                                                    \
			++g_failures;                                                                      \
			std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #condition); \
		}                                                                                      \
	} while (0)

using ed::Json;
namespace pl = ed::plugins;

Json tool_def(const char* name, const char* description = "Looks an issue up") {
	return Json::object({ { "name", name }, { "description", description },
		{ "inputSchema", Json::object({ { "type", "object" }, { "properties", Json::object({ { "key", Json::object({ { "type", "string" } }) } }) } }) } });
}

void test_names() {
	CHECK(pl::wire_key("acme.jira-lite.lookup") == "acme_jira_lite_lookup");
	CHECK(pl::wire_key("Run_Logs") == "run_logs");
	CHECK(pl::published_name("acme.jira-lite", "lookup") == "acme_jira-lite_lookup");
	CHECK(pl::published_name("a.b", "\xC3\xA9 x") == "a_b____x"); // nothing else than [A-Za-z0-9_-]
	CHECK(pl::tool_name_error("lookup").empty());
	CHECK(pl::tool_name_error("look_up-2").empty());
	CHECK(!pl::tool_name_error("").empty());
	CHECK(!pl::tool_name_error("Lookup").empty());   // lowercase only
	CHECK(!pl::tool_name_error("2lookup").empty());  // a letter first
	CHECK(!pl::tool_name_error("look.up").empty());  // the plugin's id namespaces it, not the plugin
	CHECK(!pl::tool_name_error("look up").empty());
	CHECK(!pl::tool_name_error(std::string(49, 'a')).empty());
}

void test_registry() {
	pl::AiToolRegistry r;
	const std::set<std::string> reserved = { "run_logs", "search", "delegate" };
	pl::AiTool added;
	CHECK(r.add("acme.jira-lite", tool_def("lookup"), reserved, &added).empty());
	CHECK(added.name == "acme_jira-lite_lookup" && added.tool == "lookup" && added.plugin == "acme.jira-lite");
	CHECK(r.size() == 1 && r.find("acme_jira-lite_lookup") != nullptr);
	const uint64_t rev = r.revision();
	// the same again: nothing changes; its full name given: the same tool, called by that name in the plugin
	CHECK(r.add("acme.jira-lite", tool_def("lookup"), reserved).empty());
	CHECK(r.size() == 1 && r.revision() == rev);
	CHECK(r.add("acme.jira-lite", tool_def("acme.jira-lite.lookup"), reserved).empty());
	CHECK(r.size() == 1 && r.find("acme_jira-lite_lookup")->given == "acme.jira-lite.lookup");
	// registered again with another description: replaced
	CHECK(r.add("acme.jira-lite", tool_def("lookup", "Looks an issue up, again"), reserved).empty());
	CHECK(r.size() == 1 && r.revision() > rev && r.find("acme_jira-lite_lookup")->description == "Looks an issue up, again");
	// another plugin's tool of the same short name: namespaced apart
	CHECK(r.add("other.jira", tool_def("lookup"), reserved).empty());
	CHECK(r.size() == 2 && r.find("other_jira_lookup")->plugin == "other.jira");
	// two names an engine would map to one ("a_b-c_d" vs "a_b_c-d": a_b_c_d): refused
	CHECK(r.add("a.b", tool_def("c-d"), reserved).empty());
	const std::string clash = r.add("a.b-c", tool_def("d"), reserved);
	CHECK(clash.find("collides") != std::string::npos && clash.find("a_b_c-d") != std::string::npos);
	CHECK(r.find("a_b-c_d") == nullptr);
	// Odin's own tool as an engine sees it ("run.logs" -> run_logs)
	const std::string own = r.add("run", tool_def("logs"), reserved);
	CHECK(own.find("Odin's own tool") != std::string::npos);
	// invalid definitions
	CHECK(!r.add("acme.x", Json("lookup"), reserved).empty());
	CHECK(!r.add("acme.x", tool_def("Bad Name"), reserved).empty());
	CHECK(r.add("acme.x", tool_def("nodesc", ""), reserved).find("description") != std::string::npos);
	Json bad_schema = tool_def("arr");
	bad_schema.set("inputSchema", Json::object({ { "type", "array" } }));
	CHECK(!r.add("acme.x", bad_schema, reserved).empty());
	Json no_schema = Json::object({ { "name", "plain" }, { "description", "No arguments" }, { "readOnly", true } });
	CHECK(r.add("acme.x", no_schema, reserved).empty());
	CHECK(r.find("acme_x_plain")->input_schema["type"].as_string() == "object" && r.find("acme_x_plain")->read_only);
	CHECK(r.add("acme.x", tool_def(std::string(48, 'a').c_str()), reserved).empty()); // 48 is fine alone...
	CHECK(!r.add("acme.very-long-publisher-name.and-plugin", tool_def(std::string(40, 'b').c_str()), reserved).empty()); // ...not past 64 with the id
	// the MCP list: sorted, namespaced, its plugin named
	const Json list = r.mcp_list();
	CHECK(list.size() == r.size());
	CHECK(list[0]["name"].as_string() <= list[1]["name"].as_string());
	bool found = false;
	for (const Json& t : list.items()) {
		if (t["name"].as_string() != "acme_jira-lite_lookup") continue;
		found = true;
		CHECK(t["description"].as_string().find("acme.jira-lite") != std::string::npos);
		CHECK(t["inputSchema"]["properties"].has("key"));
	}
	CHECK(found);
	// every published name is one the model APIs take
	for (const Json& t : list.items()) {
		const std::string& name = t["name"].as_string();
		CHECK(!name.empty() && name.size() <= 64 && ed::mcp::valid_tool_name(name));
	}
	CHECK(r.find_of("acme.jira-lite", "lookup") && r.find_of("acme.jira-lite", "acme.jira-lite.lookup") && r.find_of("acme.jira-lite", "acme_jira-lite_lookup"));
	CHECK(!r.find_of("other.jira", "acme.jira-lite.lookup"));
	// removing: by short or full name, only its own plugin's
	CHECK(!r.remove("other.jira", "acme_jira-lite_lookup"));
	CHECK(r.remove("other.jira", "lookup") && r.find("other_jira_lookup") == nullptr);
	CHECK(r.remove_plugin("acme.x") == 2);
	CHECK(r.of_plugin("acme.jira-lite").size() == 1);
}

void test_content() {
	Json c = pl::tool_content(Json("hello"));
	CHECK(c["content"][0]["text"].as_string() == "hello" && !c["isError"].as_bool());
	c = pl::tool_content(Json::object({ { "text", "ODN-1: x" }, { "isError", true } }));
	CHECK(c["content"][0]["text"].as_string() == "ODN-1: x" && c["isError"].as_bool());
	c = pl::tool_content(Json::object({ { "content", Json::array({ Json::object({ { "type", "text" }, { "text", "a" } }),
		Json::object({ { "type", "image" }, { "data", "iVBO" } }), Json::object({ { "type", "resource" }, { "uri", "x" } }) }) } }));
	CHECK(c["content"].size() == 2 && c["content"][1]["mimeType"].as_string() == "image/png");
	c = pl::tool_content(Json::object({ { "text", std::string(300 * 1024, 'x') } }));
	CHECK(c["content"][0]["text"].as_string().size() < 260 * 1024 && c["content"][0]["text"].as_string().find("[cut") != std::string::npos);
	c = pl::tool_content(Json());
	CHECK(c["content"].size() == 1);
	c = pl::tool_error("no");
	CHECK(c["isError"].as_bool() && c["content"][0]["text"].as_string() == "no");
}

// ---- PluginAi against fakes ----

class FakeHost final : public pl::HostLink {
public:
	struct Call {
		std::string method;
		Json params;
		std::function<void(std::optional<Json>, std::string)> done;
	};
	std::vector<Call> calls;
	std::vector<std::pair<std::string, Json>> notes;
	void request(const std::string& method, const Json& params, std::function<void(std::optional<Json>, std::string)> done) override {
		calls.push_back({ method, params, std::move(done) });
	}
	void notify(const std::string& method, const Json& params) override { notes.emplace_back(method, params); }
};

class FakePort final : public pl::AiPort {
public:
	ed::activity::Model model;
	std::vector<pl::SendPlan> sent;
	std::vector<Json> delegated;
	std::set<std::string> published;
	std::string refuse; // publish_tool's answer
	std::vector<ed::session::BotRef> bots() override { return { { "frontend", "Pixel" }, { "backend", "Forge" }, { "triager", "Triager" } }; }
	bool session_known(const std::string& s) override { return s == "s1"; }
	std::set<std::string> reserved_tools() override { return { "run_logs", "delegate" }; }
	std::string publish_tool(const pl::AiTool& t) override {
		if (refuse.empty()) published.insert(t.name);
		return refuse;
	}
	void withdraw_tool(const std::string& name) override { published.erase(name); }
	void send(const std::string&, const pl::SendPlan& plan, pl::Reply reply) override {
		sent.push_back(plan);
		reply(pl::ok(Json::object({ { "route", "fake" } })));
	}
	void delegate(const Json& params, pl::Reply reply) override {
		delegated.push_back(params);
		reply(pl::ok(Json::object({ { "id", "d1" } })));
	}
	const ed::activity::Model* activity() override { return &model; }
};

struct Answer {
	bool called = false;
	Json response;
	pl::Reply reply() {
		return [this](Json r) {
			called = true;
			response = std::move(r);
		};
	}
	bool failed() const { return called && response.has("error"); }
};

void test_permissions() {
	FakePort port;
	pl::PluginAi ai(port);
	FakeHost host;
	ai.set_host(&host);
	ai.plugin_loaded("acme.nope", { "fs:workspace" }); // no ai:sessions
	for (const char* m : { "ai.tools.register", "ai.tools.unregister", "ai.send", "ai.activity", "ai.delegate" }) {
		Answer a;
		CHECK(ai.handle("acme.nope", m, tool_def("lookup"), a.reply()));
		CHECK(a.failed() && a.response["error"].as_string().find("ai:sessions") != std::string::npos);
	}
	// a plugin not loaded at all: denied too
	Answer stranger;
	CHECK(ai.handle("who.ever", "ai.activity", Json::object(), stranger.reply()) && stranger.failed());
	CHECK(ai.tools().size() == 0 && port.sent.empty() && port.delegated.empty());
	// not an ai.* method: not ours
	Answer other;
	CHECK(!ai.handle("acme.nope", "ui.toast", Json::object(), other.reply()) && !other.called);
	// granted: registers; the permission taken back (loaded again without it): its tools go
	ai.plugin_loaded("acme.jira-lite", { pl::kAiPermission });
	Answer reg;
	CHECK(ai.handle("acme.jira-lite", "ai.tools.register", tool_def("lookup"), reg.reply()));
	CHECK(!reg.failed() && reg.response["result"]["name"].as_string() == "acme_jira-lite_lookup");
	CHECK(ai.tools().size() == 1);
	Answer collide;
	ai.plugin_loaded("run", { pl::kAiPermission });
	ai.handle("run", "ai.tools.register", tool_def("logs"), collide.reply());
	CHECK(collide.failed() && collide.response["error"].as_string().find("collides") != std::string::npos);
	CHECK(port.published == std::set<std::string>{ "acme_jira-lite_lookup" }); // offered to the bots; the refused one not
	ai.plugin_loaded("acme.jira-lite", {});
	CHECK(ai.tools().size() == 0 && port.published.empty());
	// the editor's registry refuses it: the plugin hears why, nothing is kept
	ai.plugin_loaded("acme.jira-lite", { pl::kAiPermission });
	port.refuse = "taken";
	Answer refused;
	ai.handle("acme.jira-lite", "ai.tools.register", tool_def("lookup"), refused.reply());
	CHECK(refused.failed() && refused.response["error"].as_string() == "taken" && ai.tools().size() == 0);
}

void test_forwarding() {
	FakePort port;
	pl::PluginAi ai(port);
	ai.plugin_loaded("acme.jira-lite", { pl::kAiPermission });
	Answer reg;
	ai.handle("acme.jira-lite", "ai.tools.register", tool_def("lookup"), reg.reply());
	// no host: the bot hears it
	Answer nohost;
	ai.call_tool(Json::object({ { "tool", "acme_jira-lite_lookup" } }), nohost.reply());
	CHECK(nohost.called && nohost.response["result"]["isError"].as_bool());
	FakeHost host;
	ai.set_host(&host);
	// a bot's call: forwarded as ai.tool.call { id, tool, args, caller }
	Answer a;
	ai.call_tool(Json::object({ { "tool", "acme_jira-lite_lookup" }, { "arguments", Json::object({ { "key", "ODN-1" } }) }, { "session", "s1" },
					 { "bot", "triager" }, { "cwd", "/w" } }),
		a.reply());
	CHECK(!a.called && host.calls.size() == 1);
	const FakeHost::Call& c = host.calls[0];
	CHECK(c.method == "ai.tool.call" && c.params["id"].as_string() == "acme.jira-lite" && c.params["tool"].as_string() == "lookup");
	CHECK(c.params["args"]["key"].as_string() == "ODN-1");
	CHECK(c.params["caller"]["session"].as_string() == "s1" && c.params["caller"]["bot"].as_string() == "triager");
	c.done(Json::object({ { "text", "ODN-1: Login button does nothing on Safari" } }), {});
	CHECK(a.called && a.response["result"]["content"][0]["text"].as_string() == "ODN-1: Login button does nothing on Safari");
	CHECK(!a.response["result"]["isError"].as_bool());
	// answered twice (a late duplicate): the bot got one answer
	a.called = false;
	c.done(Json("again"), {});
	CHECK(!a.called);
	// the plugin failed: an error the bot reads
	Answer b;
	ai.call_tool(Json::object({ { "tool", "acme_jira-lite_lookup" } }), b.reply());
	host.calls.back().done(std::nullopt, "the plugin did not answer in 30 s");
	CHECK(b.called && b.response["result"]["isError"].as_bool() &&
		b.response["result"]["content"][0]["text"].as_string().find("did not answer") != std::string::npos);
	// arguments that are not an object: {}
	ai.call_tool(Json::object({ { "tool", "acme_jira-lite_lookup" }, { "arguments", Json("x") } }), Answer().reply());
	CHECK(host.calls.back().params["args"].is_object());
	// an unknown tool, and a tool of a plugin unloaded since
	Answer unknown;
	ai.call_tool(Json::object({ { "tool", "acme_jira-lite_nope" } }), unknown.reply());
	CHECK(unknown.called && unknown.response["result"]["isError"].as_bool());
	ai.plugin_unloaded("acme.jira-lite");
	Answer gone;
	const size_t before = host.calls.size();
	ai.call_tool(Json::object({ { "tool", "acme_jira-lite_lookup" } }), gone.reply());
	CHECK(gone.called && gone.response["result"]["isError"].as_bool() && host.calls.size() == before);
	CHECK(ai.tools().size() == 0 && port.published.empty());
	// unregister
	ai.plugin_loaded("acme.jira-lite", { pl::kAiPermission });
	ai.handle("acme.jira-lite", "ai.tools.register", tool_def("lookup"), Answer().reply());
	Answer un, un2;
	ai.handle("acme.jira-lite", "ai.tools.unregister", Json::object({ { "name", "lookup" } }), un.reply());
	ai.handle("acme.jira-lite", "ai.tools.unregister", Json::object({ { "name", "lookup" } }), un2.reply());
	CHECK(un.called && !un.failed() && un2.failed() && ai.tools().size() == 0 && port.published.empty());
	// registered by its full name: the host is asked by the name it registered (its handler's)
	ai.handle("acme.jira-lite", "ai.tools.register", tool_def("acme.jira-lite.full"), Answer().reply());
	ai.call_tool(Json::object({ { "tool", "acme_jira-lite_full" } }), Answer().reply());
	CHECK(host.calls.back().params["tool"].as_string() == "acme.jira-lite.full");
}

void test_send() {
	const std::vector<ed::session::BotRef> bots = { { "frontend", "Pixel" }, { "backend", "Forge" } };
	auto plan = [&](Json p, bool known = true) { return pl::plan_send("acme.x", p, bots, known); };
	// to a session: a user turn, marked as the plugin's
	pl::SendPlan p = plan(Json::object({ { "session", "s1" }, { "text", "hello" } }));
	CHECK(p.error.empty() && p.route == pl::SendPlan::Route::Session && p.text == "[Plugin acme.x] hello");
	// "@frontend ..." to a session: a direct run of the bot in that chat (the chat's @bot rules)
	p = plan(Json::object({ { "session", "s1" }, { "text", "@frontend fix the button and @backend add the endpoint" } }));
	CHECK(p.error.empty() && p.route == pl::SendPlan::Route::Direct && p.direct.bots.size() == 2);
	CHECK(p.direct.bots[0].id == "frontend" && p.direct.tasks[0] == "fix the button" && p.direct.tasks[1] == "add the endpoint");
	// `to` with a session: the same as "@to text" there; "!" a fresh session of it
	p = plan(Json::object({ { "session", "s1" }, { "to", "@Pixel!" }, { "text", "fix it" } }));
	CHECK(p.route == pl::SendPlan::Route::Direct && p.direct.bots[0].id == "frontend" && p.direct.bots[0].fresh && p.original == "@frontend! fix it");
	// `to` without a session: to the bot (its running session, else its queue)
	p = plan(Json::object({ { "to", "backend" }, { "text", "add the endpoint" }, { "files", Json::array({ "/w/a.go" }) } }));
	CHECK(p.route == pl::SendPlan::Route::Bots && p.bots.size() == 1 && p.bots[0].first == "backend" && p.files.size() == 1);
	p = plan(Json::object({ { "text", "@frontend do x and @backend do y" } }));
	CHECK(p.route == pl::SendPlan::Route::Bots && p.bots.size() == 2 && p.bots[1].second == "do y");
	// refused
	CHECK(!plan(Json::object({ { "session", "s1" } })).error.empty());                                   // no text
	CHECK(plan(Json::object({ { "to", "nobody" }, { "text", "x" } })).error.find("Bots: frontend, backend") != std::string::npos);
	CHECK(!plan(Json::object({ { "session", "zz" }, { "text", "x" } }), false).error.empty());          // no such session
	CHECK(!plan(Json::object({ { "text", "just text" } })).error.empty());                              // nowhere to go
	CHECK(plan(Json::object({ { "session", "s1" }, { "text", "@frontend" } })).error.find("no task") != std::string::npos);
	// through PluginAi: the port gets the plan
	FakePort port;
	pl::PluginAi ai(port);
	ai.plugin_loaded("acme.x", { pl::kAiPermission });
	Answer a, b;
	ai.handle("acme.x", "ai.send", Json::object({ { "session", "s1" }, { "text", "@triager look at ODN-1" } }), a.reply());
	CHECK(!a.failed() && port.sent.size() == 1 && port.sent[0].route == pl::SendPlan::Route::Direct && port.sent[0].direct.bots[0].id == "triager");
	ai.handle("acme.x", "ai.send", Json::object({ { "session", "unknown" }, { "text", "x" } }), b.reply());
	CHECK(b.failed() && port.sent.size() == 1);
}

ed::activity::Item item(const char* id, const char* ws, ed::activity::State state, const char* bot) {
	ed::activity::Item it;
	it.id = id;
	it.session = id;
	it.workspace_id = ws;
	it.workspace_name = ws;
	it.state = state;
	it.bot_id = bot;
	it.title = std::string("task of ") + bot;
	it.engine = "claude";
	return it;
}

void test_activity() {
	FakePort port;
	port.model.upsert(item("s1", "w1", ed::activity::State::Working, "frontend"));
	port.model.upsert(item("s2", "w1", ed::activity::State::NeedsYou, "backend"));
	port.model.upsert(item("s3", "w2", ed::activity::State::Error, "triager"));
	Json all = pl::activity_json(port.model);
	CHECK(all["items"].size() == 3 && all["counts"]["total"].as_int() == 3 && all["counts"]["needs_you"].as_int() == 1);
	CHECK(all["items"][0]["state"].as_string() == "needs-you"); // the modal's order
	CHECK(all["workspaces"]["w1"]["working"].as_int() == 1 && all["workspaces"]["w2"]["error"].as_int() == 1);
	Json w2 = pl::activity_json(port.model, "w2");
	CHECK(w2["items"].size() == 1 && w2["items"][0]["bot"].as_string() == "triager" && w2["items"][0]["engine"].as_string() == "claude");
	Json one = pl::activity_json(port.model, {}, "s1");
	CHECK(one["items"].size() == 1 && one["items"][0]["session"].as_string() == "s1");
	// through PluginAi; and the events: only to the plugins granted ai:sessions, counts only
	pl::PluginAi ai(port);
	FakeHost host;
	ai.set_host(&host);
	ai.plugin_loaded("acme.yes", { pl::kAiPermission });
	ai.plugin_loaded("acme.no", { "fs:workspace" });
	Answer a;
	ai.handle("acme.yes", "ai.activity", Json::object({ { "workspace", "w1" } }), a.reply());
	CHECK(!a.failed() && a.response["result"]["items"].size() == 2);
	ai.activity_changed();
	CHECK(host.notes.size() == 1 && host.notes[0].first == "event" && host.notes[0].second["id"].as_string() == "acme.yes");
	CHECK(host.notes[0].second["kind"].as_string() == "activity_changed" && host.notes[0].second["data"]["counts"]["error"].as_int() == 1);
	CHECK(!host.notes[0].second["data"].has("items"));
}

void test_delegate() {
	std::string error;
	auto p = pl::delegate_params("acme.x", Json::object({ { "bot", "@backend" }, { "task", "add the endpoint" }, { "isolate", true }, { "session", "s1" },
										   { "files", Json::array({ "/w/a.go" }) }, { "context", "from ODN-2" }, { "worktree", "/tmp/evil" } }),
		error);
	CHECK(p && (*p)["teammate"].as_string() == "backend" && (*p)["task"].as_string() == "add the endpoint" && (*p)["isolate"].as_bool());
	CHECK((*p)["session"].as_string() == "s1" && (*p)["files"].size() == 1 && !(*p)["wait"].as_bool(true));
	CHECK((*p)["context"].as_string().find("acme.x") != std::string::npos && (*p)["context"].as_string().find("ODN-2") != std::string::npos);
	CHECK(!p->has("worktree")); // the orchestrator makes worktrees (isolate), never a path from a plugin
	CHECK(!pl::delegate_params("acme.x", Json::object({ { "bot", "backend" } }), error));
	FakePort port;
	pl::PluginAi ai(port);
	ai.plugin_loaded("acme.x", { pl::kAiPermission });
	Answer a;
	ai.handle("acme.x", "ai.delegate", Json::object({ { "teammate", "backend" }, { "task", "t" } }), a.reply());
	CHECK(!a.failed() && port.delegated.size() == 1 && a.response["result"]["id"].as_string() == "d1");
}

// ---- odin-editor --mcp with plugin tools (a fake editor) ----

class FakeEditor final : public ed::mcp::EditorLink {
public:
	std::vector<std::pair<std::string, Json>> calls;
	bool plugins = true;
	std::optional<Json> call(const std::string& method, const Json& params, std::string& error) override {
		calls.emplace_back(method, params);
		if (method == "mcp_tools") {
			if (!plugins) {
				error = "the editor is not running";
				return std::nullopt;
			}
			return Json::object({ { "tools", Json::array({ Json::object({ { "name", "acme_jira-lite_lookup" }, { "description", "x" }, { "owner", "acme.jira-lite" },
										   { "inputSchema", Json::object({ { "type", "object" } }) } }),
										   Json::object({ { "name", "search" }, { "owner", "acme.jira-lite" }, { "description", "a plugin may not shadow a built-in" } }) }) } });
		}
		if (method == "mcp_tool_call")
			return pl::tool_content(Json::object({ { "text", "ODN-1: " + params["arguments"]["key"].as_string() } }));
		return Json::object({ { "text", "done: " + method } });
	}
};

void test_mcp() {
	FakeEditor editor;
	ed::mcp::Server server(editor, "sess-7", "/w");
	auto ask = [&](const std::string& line) {
		const auto out = server.handle(line);
		return out ? Json::parse(*out).value_or(Json()) : Json();
	};
	const size_t builtins = ed::mcp::Server::tools()["tools"].size();
	Json list = ask(R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})");
	CHECK(list["result"]["tools"].size() == builtins + 1);
	bool listed = false;
	int searches = 0;
	for (const Json& t : list["result"]["tools"].items()) {
		listed = listed || (t["name"].as_string() == "acme_jira-lite_lookup" && !t.has("owner"));
		searches += t["name"].as_string() == "search";
	}
	CHECK(listed && searches == 1);
	// no editor: the built-ins only
	editor.plugins = false;
	list = ask(R"({"jsonrpc":"2.0","id":2,"method":"tools/list"})");
	CHECK(list["result"]["tools"].size() == builtins);
	// a call: forwarded with the session and folder, the plugin's content returned (the list may be asked first)
	editor.plugins = true;
	editor.calls.clear();
	Json r = ask(R"({"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"acme_jira-lite_lookup","arguments":{"key":"ODN-1"}}})");
	CHECK(!editor.calls.empty() && editor.calls.back().first == "mcp_tool_call");
	CHECK(!editor.calls.empty() && editor.calls.back().second["name"].as_string() == "acme_jira-lite_lookup" &&
		editor.calls.back().second["session"].as_string() == "sess-7" && editor.calls.back().second["cwd"].as_string() == "/w");
	CHECK(r["result"]["content"][0]["text"].as_string() == "ODN-1: ODN-1" && !r["result"]["isError"].as_bool());
	// not a plugin's name, not a built-in: unknown, nothing asked
	editor.calls.clear();
	r = ask(R"({"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"nonsense","arguments":{}}})");
	bool called = false;
	for (const auto& [method, params] : editor.calls) called = called || method != "mcp_tools"; // the list may be asked again
	CHECK(!called && r["result"]["isError"].as_bool());
}

} // namespace

int main() {
	test_names();
	test_registry();
	test_content();
	test_permissions();
	test_forwarding();
	test_send();
	test_activity();
	test_delegate();
	test_mcp();
	std::fprintf(stderr, "plugin_ai: %d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
