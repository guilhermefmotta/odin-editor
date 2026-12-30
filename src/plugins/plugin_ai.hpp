// AI plugins (docs/plans/plugins.md, P4; the host protocol G3, the MCP tool registry G4): what a plugin
// running in odin-plugin-host may do with the bots, on every engine (Claude Code, Codex / ACP, Antigravity,
// Kiro, OpenCode). The editor owns the context: a plugin reaches the bots only through these calls, each
// checked here against the permissions the user granted (the editor is the authority, G3).
//
// Host -> editor requests (all need the permission `ai:sessions`):
//   ai.tools.register  { name, title?, description, inputSchema?, readOnly? }  a tool every bot can call:
//                      listed by `odin-editor --mcp` (tools/list asks the editor for them: mcp::editor_tools()),
//                      named `<plugin>_<tool>` with [A-Za-z0-9_-] only ("acme_jira-lite_lookup" of
//                      acme.jira-lite: model APIs refuse a '.' in a tool's name); a call is forwarded to the host
//                      as `ai.tool.call { id, tool, args, caller }` and its content returned to the bot.
//                      Names are namespaced by the plugin's id; a name another plugin (or a built-in tool, as
//                      an engine that maps '.' / '-' to '_' would see it) already has is refused.
//   ai.tools.unregister { name }
//   ai.send            { to?, session?, text, files? }  a message to a bot or a session, with the chat's
//                      "@bot" semantics (session/direct_route): to a session, "@frontend fix x" goes straight
//                      to that bot as a direct run of that chat; plain text is a user turn of the session; to a
//                      bot without a session it goes to its running session, else its queue (agentmsg).
//   ai.activity        { workspace?, session? }  the activity model (activity/activity_model): items, states,
//                      counts per workspace
//   ai.delegate        { bot, task, context?, files?, session?, cwd?, isolate?, engine?, model?, report? } a
//                      delegation started through the orchestrator (flow/), the same path as the MCP `delegate`
//                      tool: the file claims, the per-folder limit and the worktree rules apply as they do there.
// Editor -> host: `ai.tool.call` (above); the notification `event { id, kind: "activity_changed", data }`
// (counts only: the items through ai.activity) to the plugins granted `ai:sessions`.
//
// This file is the pure part (unit tested in tests/unit_plugin_ai.cpp): the tool registry, the request
// handlers against two small interfaces (AiPort: the app; HostLink: the plugin host), the payload shapes.
// plugin_ai_app.cpp wires it to the running editor.
#pragma once

#include "core/json.hpp"
#include "session/direct_route.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace ed::activity {
class Model;
}

namespace ed::plugins {

inline constexpr const char* kAiPermission = "ai:sessions";

// what the editor's IPC answers (as ipc::Server::Reply): { "result": ... } or { "error": "..." }
using Reply = std::function<void(Json response)>;
Json ok(Json result);
Json fail(const std::string& message);

// ---- the plugin tools (G4) ----

struct AiTool {
	std::string plugin;      // "acme.jira-lite"
	std::string tool;        // its own name: "lookup"
	std::string given;       // the name as the plugin registered it (its host finds the handler by it)
	std::string name;        // what the bots call: "acme_jira-lite_lookup"
	std::string dotted() const { return plugin + "." + tool; } // how the user reads it: "acme.jira-lite.lookup"
	std::string title, description;
	Json input_schema;       // a JSON schema object ({"type":"object"} when the plugin gave none)
	bool read_only = false;
};

// what an engine that keeps only [a-z0-9_] of a tool's name would call it ("acme.jira-lite.lookup" ->
// "acme_jira_lite_lookup"): two tools may not meet there
std::string wire_key(std::string_view name);
// the name a plugin's tool is published with: "acme.jira-lite", "lookup" -> "acme_jira-lite_lookup"
std::string published_name(std::string_view plugin, std::string_view tool);
// "" when `tool` is a valid short name (1..48 of [a-z0-9_-], a letter first), else why not
std::string tool_name_error(std::string_view tool);

// the tool's MCP definition (a tools/list entry)
Json mcp_definition(const AiTool& tool);

class AiToolRegistry {
public:
	// adds (or replaces: the same plugin registering its tool again) the tool `def` of `plugin`; `reserved`:
	// the built-in tools' names. "" when added, else why not (nothing changed)
	std::string add(const std::string& plugin, const Json& def, const std::set<std::string>& reserved, AiTool* added = nullptr);
	// `tool`: its short name, its dotted one or the published one; false when that plugin has no such tool
	bool remove(const std::string& plugin, const std::string& tool);
	// a plugin's tool by any of its names; nullptr when it has none such
	const AiTool* find_of(const std::string& plugin, const std::string& tool) const;
	// every tool of the plugin (unloaded, disabled, crashed): how many went
	size_t remove_plugin(const std::string& plugin);
	const AiTool* find(const std::string& name) const;
	std::vector<const AiTool*> of_plugin(const std::string& plugin) const;
	// the MCP tool definitions (tools/list), sorted by name
	Json mcp_list() const;
	size_t size() const { return tools_.size(); }
	uint64_t revision() const { return revision_; }

private:
	std::map<std::string, AiTool> tools_; // by published name
	uint64_t revision_ = 0;
};

// what an `ai.tool.call` answered, as MCP content { content: [...], isError }: a string, { text }, { content: [...] }
// (text and image blocks kept), { isError | is_error }; texts past 256 KB are cut
Json tool_content(const Json& result);
// a tool error as MCP content
Json tool_error(const std::string& text);

// ---- ai.send ----

struct SendPlan {
	enum class Route { None, Session, Direct, Bots };
	Route route = Route::None;
	std::string session;                // Session / Direct: the chat
	std::string text;                   // Session: the user turn (marked as the plugin's)
	std::string original;               // Direct: the message as written ("@frontend fix x")
	session::DirectMessage direct;      // Direct: the bots and their tasks
	std::vector<std::pair<std::string, std::string>> bots; // Bots: (bot, its message), no chat
	std::vector<std::string> files;
	std::string error;
};
// `session_known`: the `session` given is one of the editor's (open or kept)
SendPlan plan_send(const std::string& plugin, const Json& params, const std::vector<session::BotRef>& bots, bool session_known);
// how a plugin's text reads in a session / to a bot ("[Plugin acme.jira-lite] ...")
std::string plugin_marked(const std::string& plugin, const std::string& text);

// ---- ai.activity ----

// { revision, counts, workspaces: { <id>: counts }, items: [...] } of `workspace` ("" every one); `session` set:
// only that session's item
Json activity_json(const activity::Model& model, const std::string& workspace = {}, const std::string& session = {});
Json counts_json(const activity::Model& model);

// ---- ai.delegate ----

// the params of the MCP `delegate` handler (flow/flow_center) for a plugin's ai.delegate; nullopt with `error`
std::optional<Json> delegate_params(const std::string& plugin, const Json& params, std::string& error);

// ---- the two sides ----

// the plugin host (plugin_ai_app.cpp: HostClient)
class HostLink {
public:
	virtual ~HostLink() = default;
	// an editor -> host request; `done` once (on the UI thread) with the result, or nullopt and an error
	virtual void request(const std::string& method, const Json& params, std::function<void(std::optional<Json> result, std::string error)> done) = 0;
	virtual void notify(const std::string& method, const Json& params) = 0;
};

// the running editor (plugin_ai_app.cpp; the tests have a fake)
class AiPort {
public:
	virtual ~AiPort() = default;
	// the bots a message can address (enabled, not the orchestrator)
	virtual std::vector<session::BotRef> bots() = 0;
	virtual bool session_known(const std::string& session) = 0;
	// the built-in MCP tools' names
	virtual std::set<std::string> reserved_tools() = 0;
	// a tool offered to every bot from now on (mcp::editor_tools()): "" or why not; and taken back
	virtual std::string publish_tool(const AiTool& tool) = 0;
	virtual void withdraw_tool(const std::string& name) = 0;
	// a plan of ai.send carried out: the reply says where it went
	virtual void send(const std::string& plugin, const SendPlan& plan, Reply reply) = 0;
	virtual void delegate(const Json& params, Reply reply) = 0;
	virtual const activity::Model* activity() = 0;
};

class PluginAi {
public:
	explicit PluginAi(AiPort& port) : port_(port) {}
	void set_host(HostLink* host) { host_ = host; }
	HostLink* host() const { return host_; }

	// the plugin host loaded / unloaded a plugin (its granted permissions); an unloaded one's tools go
	void plugin_loaded(const std::string& plugin, const std::vector<std::string>& granted);
	void plugin_unloaded(const std::string& plugin);
	bool granted(const std::string& plugin, std::string_view permission) const;
	std::vector<std::string> plugins() const;

	// a host request of `plugin`: true when `method` is one of ai.* (answered through `reply`, once)
	bool handle(const std::string& plugin, const std::string& method, const Json& params, Reply reply);

	// a bot's call of a published tool: { tool, arguments, session?, cwd?, bot?, engine? } -> MCP content
	// { content, isError }, always as a result (the bot reads the errors)
	void call_tool(const Json& params, Reply reply);

	// the activity model changed: `event activity_changed` to the plugins granted ai:sessions (data: the counts)
	void activity_changed();

	const AiToolRegistry& tools() const { return tools_; }

private:
	void drop_tools(const std::string& plugin);
	AiPort& port_;
	HostLink* host_ = nullptr;
	AiToolRegistry tools_;
	std::map<std::string, std::set<std::string>> granted_; // loaded plugins
};

} // namespace ed::plugins

// ---- the running editor's side (plugin_ai_app.cpp) ----
namespace ed {
class EditorApp;
} // namespace ed

namespace ed::plugins {

// The editor's AI-plugin center: PluginAi on the app (sessions, the @bot routing, the bots' queues, the
// orchestrator, the activity hub), its tools in mcp::editor_tools(), the plugin host's ai.* requests
// (HostClient::set_handler), the activity events.
class AiCenter {
public:
	static AiCenter& of(EditorApp& app); // lives as long as the app
	void init();
	PluginAi& ai();
	// tests (EDITOR_RUN pluginai:...): "load:<plugin dir>" (the host loads it, its manifest's permissions
	// granted), "load-denied:<dir>" (without ai:sessions), "unload:<id>", "dump"
	void test(const std::string& what);

	struct Impl;
	explicit AiCenter(EditorApp& app);
	~AiCenter();

private:
	std::unique_ptr<Impl> impl_;
};

} // namespace ed::plugins
