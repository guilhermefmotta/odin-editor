#include "plugins/plugin_ai.hpp"

#include "activity/activity_model.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <utility>

namespace ed::plugins {

Json ok(Json result) { return Json::object({ { "result", std::move(result) } }); }
Json fail(const std::string& message) { return Json::object({ { "error", message } }); }

namespace {

constexpr size_t kMaxText = 256 * 1024;
constexpr size_t kMaxName = 64;

bool lower_alnum(char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); }

std::string cut(std::string text, size_t max) {
	if (text.size() <= max) return text;
	size_t at = max;
	while (at > 0 && (static_cast<unsigned char>(text[at]) & 0xC0) == 0x80) --at; // not inside a UTF-8 character
	text.resize(at);
	return text + "\n[cut: the tool's answer was longer than 256 KB]";
}

std::string denied(const std::string& plugin) {
	return std::format("permission {} not granted to plugin {} (its manifest asks for it; the user approves it in Plugins)", kAiPermission, plugin);
}

} // namespace

std::string wire_key(std::string_view name) {
	std::string out;
	out.reserve(name.size());
	for (char c : name) {
		const char l = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		out += lower_alnum(l) ? l : '_';
	}
	return out;
}

std::string published_name(std::string_view plugin, std::string_view tool) {
	std::string out(plugin);
	out += '_';
	out += tool;
	for (char& c : out)
		if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '-') c = '_';
	return out;
}

std::string tool_name_error(std::string_view tool) {
	if (tool.empty()) return "a tool needs a name";
	if (tool.size() > 48) return std::format("tool name \"{}\" is longer than 48 characters", tool);
	if (!(tool[0] >= 'a' && tool[0] <= 'z')) return std::format("tool name \"{}\" must start with a lowercase letter", tool);
	for (char c : tool)
		if (!lower_alnum(c) && c != '_' && c != '-')
			return std::format("tool name \"{}\": only a-z, 0-9, '_' and '-' (it is namespaced by the plugin's id on its own)", tool);
	return {};
}

// ---- AiToolRegistry ----

std::string AiToolRegistry::add(const std::string& plugin, const Json& def, const std::set<std::string>& reserved, AiTool* added) {
	if (plugin.empty()) return "no plugin";
	if (!def.is_object()) return "ai.tools.register needs a tool definition (an object with a name)";
	std::string tool = def["name"].as_string();
	const std::string given = tool;
	// "acme.jira-lite.lookup" given in full: its short name
	if (tool.starts_with(plugin + ".")) tool = tool.substr(plugin.size() + 1);
	if (std::string why = tool_name_error(tool); !why.empty()) return why;
	AiTool t;
	t.plugin = plugin;
	t.tool = tool;
	t.given = given;
	t.name = published_name(plugin, tool);
	if (t.name.size() > kMaxName) return std::format("tool name \"{}\" is longer than {} characters with its plugin's id", t.name, kMaxName);
	t.title = def["title"].as_string_or(t.dotted());
	t.description = def["description"].as_string();
	if (t.description.empty()) return std::format("tool \"{}\" needs a description (the bots read it to know when to call it)", t.name);
	const Json& schema = def.has("inputSchema") ? def["inputSchema"] : def["input_schema"];
	if (schema.is_null()) t.input_schema = Json::object({ { "type", "object" }, { "properties", Json::object() } });
	else if (!schema.is_object() || schema["type"].as_string_or("object") != "object") return std::format("tool \"{}\": inputSchema must be a JSON schema of type object", t.name);
	else {
		t.input_schema = schema;
		if (!t.input_schema.has("type")) t.input_schema.set("type", "object");
	}
	t.read_only = def.has("readOnly") ? def["readOnly"].as_bool() : def["read_only"].as_bool();
	// a built-in tool, as an engine that maps '.' / '-' to '_' sees the name
	const std::string key = wire_key(t.name);
	for (const std::string& r : reserved)
		if (r == t.name || wire_key(r) == key) return std::format("tool \"{}\" collides with Odin's own tool \"{}\"", t.name, r);
	for (const auto& [name, other] : tools_) {
		if (other.plugin == plugin && other.tool == tool) continue; // its own, registered again: replaced
		if (name == t.name || wire_key(name) == key)
			return std::format("tool \"{}\" collides with \"{}\" of plugin {}", t.name, name, other.plugin);
	}
	if (const auto it = tools_.find(t.name); it != tools_.end() && it->second.title == t.title && it->second.description == t.description &&
		it->second.input_schema.dump() == t.input_schema.dump() && it->second.read_only == t.read_only && it->second.given == t.given) {
		if (added) *added = it->second;
		return {}; // the same again: nothing changed
	}
	if (added) *added = t;
	tools_[t.name] = std::move(t);
	++revision_;
	return {};
}

bool AiToolRegistry::remove(const std::string& plugin, const std::string& tool) {
	const AiTool* t = find_of(plugin, tool);
	if (!t) return false;
	tools_.erase(std::string(t->name));
	++revision_;
	return true;
}

const AiTool* AiToolRegistry::find_of(const std::string& plugin, const std::string& tool) const {
	for (const auto& [name, t] : tools_)
		if (t.plugin == plugin && (tool == t.tool || tool == t.name || tool == t.dotted())) return &t;
	return nullptr;
}

size_t AiToolRegistry::remove_plugin(const std::string& plugin) {
	const size_t n = std::erase_if(tools_, [&](const auto& kv) { return kv.second.plugin == plugin; });
	if (n) ++revision_;
	return n;
}

const AiTool* AiToolRegistry::find(const std::string& name) const {
	const auto it = tools_.find(name);
	return it == tools_.end() ? nullptr : &it->second;
}

std::vector<const AiTool*> AiToolRegistry::of_plugin(const std::string& plugin) const {
	std::vector<const AiTool*> out;
	for (const auto& [name, t] : tools_)
		if (t.plugin == plugin) out.push_back(&t);
	return out;
}

Json mcp_definition(const AiTool& t) {
	return Json::object({ { "name", t.name }, { "title", t.title }, { "description", t.description + " (" + t.dotted() + ", from the Odin plugin " + t.plugin + ")" },
		{ "inputSchema", t.input_schema }, { "annotations", Json::object({ { "readOnlyHint", t.read_only }, { "openWorldHint", true } }) } });
}

Json AiToolRegistry::mcp_list() const {
	Json list = Json::array();
	for (const auto& [name, t] : tools_) list.push(mcp_definition(t));
	return list;
}

// ---- tool content ----

Json tool_error(const std::string& text) {
	return Json::object({ { "content", Json::array({ Json::object({ { "type", "text" }, { "text", text } }) }) }, { "isError", true } });
}

Json tool_content(const Json& result) {
	auto text_block = [](std::string text) { return Json::object({ { "type", "text" }, { "text", cut(std::move(text), kMaxText) } }); };
	Json content = Json::array();
	bool error = false;
	if (result.is_string()) content.push(text_block(result.as_string()));
	else if (result.is_object()) {
		error = result.has("isError") ? result["isError"].as_bool() : result["is_error"].as_bool();
		if (result["content"].is_array()) {
			for (const Json& b : result["content"].items()) {
				const std::string type = b["type"].as_string();
				if (type == "text" && b["text"].is_string()) content.push(text_block(b["text"].as_string()));
				else if (type == "image" && b["data"].is_string())
					content.push(Json::object({ { "type", "image" }, { "data", b["data"].as_string() }, { "mimeType", b["mimeType"].as_string_or("image/png") } }));
			}
		} else if (result["text"].is_string()) content.push(text_block(result["text"].as_string()));
		else content.push(text_block(result.dump()));
	} else if (!result.is_null()) content.push(text_block(result.dump()));
	if (content.size() == 0) content.push(text_block(""));
	return Json::object({ { "content", std::move(content) }, { "isError", error } });
}

// ---- ai.send ----

std::string plugin_marked(const std::string& plugin, const std::string& text) { return "[Plugin " + plugin + "] " + text; }

SendPlan plan_send(const std::string& plugin, const Json& params, const std::vector<session::BotRef>& bots, bool session_known) {
	SendPlan p;
	const std::string text = params["text"].as_string();
	p.session = params["session"].as_string();
	for (const Json& f : params["files"].items())
		if (f.is_string() && !f.as_string().empty()) p.files.push_back(f.as_string());
	if (text.empty()) {
		p.error = "ai.send needs a text";
		return p;
	}
	auto roster = [&] {
		std::string ids;
		for (const session::BotRef& b : bots) ids += (ids.empty() ? "" : ", ") + b.id;
		return ids.empty() ? std::string("none") : ids;
	};
	if (!p.session.empty() && !session_known) {
		p.error = std::format("no session \"{}\" (ai.activity lists them)", p.session);
		return p;
	}
	std::string to = params["to"].as_string();
	if (to.starts_with("@")) to = to.substr(1);
	if (!to.empty()) {
		bool fresh = false;
		if (to.ends_with("!")) {
			fresh = true;
			to.pop_back();
		}
		const int i = session::match_bot(to, bots);
		if (i < 0) {
			p.error = std::format("no bot \"{}\". Bots: {}", to, roster());
			return p;
		}
		const std::string& id = bots[static_cast<size_t>(i)].id;
		if (!p.session.empty()) {
			// "@to text" in that chat: a direct run of the bot, the chat's rules
			p.route = SendPlan::Route::Direct;
			p.original = "@" + id + (fresh ? "! " : " ") + text;
			p.direct.bots.push_back({ id, fresh });
			p.direct.tasks.push_back(text);
			return p;
		}
		p.route = SendPlan::Route::Bots;
		p.bots.emplace_back(id, text);
		return p;
	}
	// the text names the bots itself ("@frontend fix x and @backend do y")
	if (const auto m = session::parse_direct(text, bots)) {
		for (size_t i = 0; i < m->bots.size(); ++i) {
			if (m->tasks[i].empty()) {
				p.error = std::format("no task for @{} (\"@{} fix the button\")", m->bots[i].id, m->bots[i].id);
				return p;
			}
		}
		if (!p.session.empty()) {
			p.route = SendPlan::Route::Direct;
			p.original = text;
			p.direct = *m;
			return p;
		}
		p.route = SendPlan::Route::Bots;
		for (size_t i = 0; i < m->bots.size(); ++i) p.bots.emplace_back(m->bots[i].id, m->tasks[i]);
		return p;
	}
	if (p.session.empty()) {
		p.error = std::format("ai.send needs `to` (a bot: {}) or `session` (ai.activity lists them), or a text that starts with @bot", roster());
		return p;
	}
	p.route = SendPlan::Route::Session;
	p.text = plugin_marked(plugin, text);
	return p;
}

// ---- ai.activity ----

namespace {

Json counts_of(const activity::Counts& c) {
	return Json::object({ { "needs_you", c.needs_you }, { "error", c.error }, { "stuck", c.stuck }, { "working", c.working }, { "queued", c.queued },
		{ "done_unread", c.unread }, { "idle", c.idle }, { "open", c.open }, { "total", c.total() } });
}

Json item_json(const activity::Item& it) {
	return Json::object({ { "id", it.id }, { "kind", activity::kind_key(it.kind) }, { "state", activity::state_key(it.state) },
		{ "need", activity::need_key(it.need) }, { "session", it.session }, { "caller", it.caller }, { "workspace", it.workspace_id },
		{ "workspace_name", it.workspace_name }, { "folder", it.folder }, { "bot", it.bot_id }, { "bot_name", it.bot_name }, { "engine", it.engine },
		{ "model", it.model }, { "title", it.title }, { "snippet", it.snippet }, { "since", static_cast<double>(it.since) },
		{ "finished_at", static_cast<double>(it.finished_at) }, { "open", it.open }, { "prompts", static_cast<int>(it.prompts.size()) } });
}

} // namespace

Json counts_json(const activity::Model& model) {
	Json per = Json::object();
	for (const auto& [ws, c] : model.counts_by_workspace()) per.set(ws, counts_of(c));
	return Json::object({ { "revision", static_cast<double>(model.revision()) }, { "counts", counts_of(model.counts()) }, { "workspaces", std::move(per) } });
}

Json activity_json(const activity::Model& model, const std::string& workspace, const std::string& session) {
	Json out = counts_json(model);
	Json items = Json::array();
	if (!session.empty()) {
		if (const activity::Item* it = model.of_session(session)) items.push(item_json(*it));
	} else {
		for (const activity::Item* it : model.sorted(workspace)) items.push(item_json(*it));
	}
	out.set("items", std::move(items));
	return out;
}

// ---- ai.delegate ----

std::optional<Json> delegate_params(const std::string& plugin, const Json& params, std::string& error) {
	const std::string bot = params["bot"].as_string_or(params["teammate"].as_string());
	const std::string task = params["task"].as_string();
	if (bot.empty() || task.empty()) {
		error = "ai.delegate needs a bot and a task";
		return std::nullopt;
	}
	Json p = Json::object({ { "teammate", bot.starts_with("@") ? bot.substr(1) : bot }, { "task", task }, { "wait", false } });
	std::string context = "Started by the Odin plugin " + plugin + ".";
	if (const std::string c = params["context"].as_string(); !c.empty()) context += "\n\n" + c;
	p.set("context", context);
	for (const char* key : { "session", "cwd", "engine", "model", "report", "stage" })
		if (params[key].is_string() && !params[key].as_string().empty()) p.set(key, params[key].as_string());
	if (params["isolate"].is_bool()) p.set("isolate", params["isolate"].as_bool());
	if (params["files"].is_array()) {
		Json files = Json::array();
		for (const Json& f : params["files"].items())
			if (f.is_string()) files.push(f.as_string());
		p.set("files", std::move(files));
	}
	// a worktree the delegation must work in is the orchestrator's to make (isolate), never a plugin's path
	return p;
}

// ---- PluginAi ----

void PluginAi::drop_tools(const std::string& plugin) {
	for (const AiTool* t : tools_.of_plugin(plugin)) port_.withdraw_tool(t->name);
	tools_.remove_plugin(plugin);
}

void PluginAi::plugin_loaded(const std::string& plugin, const std::vector<std::string>& granted) {
	granted_[plugin] = std::set<std::string>(granted.begin(), granted.end());
	if (!this->granted(plugin, kAiPermission)) drop_tools(plugin); // a permission taken back
}

void PluginAi::plugin_unloaded(const std::string& plugin) {
	granted_.erase(plugin);
	drop_tools(plugin);
}

bool PluginAi::granted(const std::string& plugin, std::string_view permission) const {
	const auto it = granted_.find(plugin);
	return it != granted_.end() && it->second.contains(std::string(permission));
}

std::vector<std::string> PluginAi::plugins() const {
	std::vector<std::string> out;
	for (const auto& [id, g] : granted_) out.push_back(id);
	return out;
}

bool PluginAi::handle(const std::string& plugin, const std::string& method, const Json& params, Reply reply) {
	if (method != "ai.tools.register" && method != "ai.tools.unregister" && method != "ai.send" && method != "ai.activity" && method != "ai.delegate")
		return false;
	if (!granted(plugin, kAiPermission)) {
		reply(fail(denied(plugin)));
		return true;
	}
	if (method == "ai.tools.register") {
		AiTool added;
		std::string why = tools_.add(plugin, params, port_.reserved_tools(), &added);
		if (why.empty()) {
			why = port_.publish_tool(added);
			if (!why.empty()) {
				port_.withdraw_tool(added.name); // an older definition of it
				tools_.remove(plugin, added.tool);
			}
		}
		if (!why.empty()) reply(fail(why));
		else reply(ok(Json::object({ { "name", added.name } })));
		return true;
	}
	if (method == "ai.tools.unregister") {
		const std::string tool = params["name"].as_string();
		const AiTool* t = tools_.find_of(plugin, tool);
		if (!t) reply(fail(std::format("plugin {} has no tool \"{}\"", plugin, tool)));
		else {
			port_.withdraw_tool(t->name);
			tools_.remove(plugin, tool);
			reply(ok(Json::object({ { "removed", true } })));
		}
		return true;
	}
	if (method == "ai.send") {
		const std::string session = params["session"].as_string();
		SendPlan plan = plan_send(plugin, params, port_.bots(), !session.empty() && port_.session_known(session));
		if (!plan.error.empty()) {
			reply(fail(plan.error));
			return true;
		}
		port_.send(plugin, plan, std::move(reply));
		return true;
	}
	if (method == "ai.activity") {
		const activity::Model* model = port_.activity();
		if (!model) reply(fail("the activity model is not ready"));
		else reply(ok(activity_json(*model, params["workspace"].as_string(), params["session"].as_string())));
		return true;
	}
	// ai.delegate
	std::string error;
	const auto p = delegate_params(plugin, params, error);
	if (!p) {
		reply(fail(error));
		return true;
	}
	port_.delegate(*p, std::move(reply));
	return true;
}

void PluginAi::call_tool(const Json& params, Reply reply) {
	const std::string name = params["tool"].as_string();
	const AiTool* t = tools_.find(name);
	if (!t) {
		reply(ok(tool_error("Unknown tool: " + name + " (no plugin registers it now)")));
		return;
	}
	if (!host_) {
		reply(ok(tool_error("The plugin host is not running: " + t->plugin + " cannot answer " + name + " now.")));
		return;
	}
	if (!granted(t->plugin, kAiPermission)) {
		reply(ok(tool_error(denied(t->plugin))));
		return;
	}
	// who calls: ids only (what the editor knows of the session; its conversation stays the editor's)
	Json caller = Json::object();
	for (const char* key : { "session", "cwd", "bot", "engine" })
		if (params[key].is_string() && !params[key].as_string().empty()) caller.set(key, params[key].as_string());
	const Json args = params["arguments"].is_object() ? params["arguments"] : Json::object();
	const std::string plugin = t->plugin, tool = t->given;
	auto once = std::make_shared<bool>(false);
	host_->request("ai.tool.call", Json::object({ { "id", plugin }, { "tool", tool }, { "args", args }, { "caller", std::move(caller) } }),
		[reply = std::move(reply), once, plugin, name](std::optional<Json> result, std::string error) {
			if (std::exchange(*once, true)) return;
			if (!result) reply(ok(tool_error(std::format("{} failed in plugin {}: {}", name, plugin, error.empty() ? std::string("no answer") : error))));
			else reply(ok(tool_content(*result)));
		});
}

void PluginAi::activity_changed() {
	if (!host_) return;
	const activity::Model* model = port_.activity();
	if (!model) return;
	const Json data = counts_json(*model);
	for (const auto& [plugin, g] : granted_)
		if (g.contains(kAiPermission)) host_->notify("event", Json::object({ { "id", plugin }, { "kind", "activity_changed" }, { "data", data } }));
}

} // namespace ed::plugins
