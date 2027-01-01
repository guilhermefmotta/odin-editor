#include "mcp/tool_registry.hpp"

#include "mcp/mcp_server.hpp"

#include <algorithm>
#include <cctype>

namespace ed::mcp {

bool valid_tool_name(std::string_view name) {
	if (name.empty() || name.size() > 64) return false;
	return std::all_of(name.begin(), name.end(), [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-'; });
}

bool normalize_definition(const Json& given, Json& out, std::string& error) {
	if (!given.is_object()) {
		error = "a tool definition is a JSON object";
		return false;
	}
	const std::string name = given["name"].as_string();
	if (!valid_tool_name(name)) {
		error = "a bad tool name \"" + name + "\" (1..64 of A-Z a-z 0-9 _ -)";
		return false;
	}
	const std::string description = given["description"].as_string();
	if (description.empty()) {
		error = "the tool " + name + " has no description";
		return false;
	}
	Json schema = given.has("inputSchema") ? given["inputSchema"] : given["input_schema"];
	if (schema.is_null()) schema = Json::object({ { "type", "object" }, { "properties", Json::object() } });
	if (!schema.is_object()) {
		error = "the tool " + name + "'s inputSchema is not an object";
		return false;
	}
	if (!schema.has("type")) schema.set("type", "object");
	Json annotations = given["annotations"].is_object() ? given["annotations"] : Json::object();
	if (!annotations.has("readOnlyHint")) annotations.set("readOnlyHint", given["readOnly"].as_bool(false));
	if (!annotations.has("openWorldHint")) annotations.set("openWorldHint", false);
	out = Json::object({ { "name", name }, { "title", given["title"].as_string_or(name) }, { "description", description },
		{ "inputSchema", std::move(schema) }, { "annotations", std::move(annotations) } });
	return true;
}

ToolRegistry ToolRegistry::with_builtins() {
	ToolRegistry r;
	const Json listed = Server::tools();
	for (const Json& def : listed["tools"].items()) {
		Tool t;
		t.name = def["name"].as_string();
		t.owner = kBuiltinOwner;
		t.definition = def;
		r.tools_.push_back(std::move(t));
	}
	r.revision_ = 1;
	return r;
}

bool ToolRegistry::builtin(std::string_view name) const {
	const Tool* t = find(name);
	return t && t->owner == kBuiltinOwner;
}

bool ToolRegistry::add(Tool tool, std::string* error) {
	auto fail = [&](std::string why) {
		if (error) *error = std::move(why);
		return false;
	};
	if (tool.owner.empty()) return fail("a tool needs its owner");
	if (tool.owner == kBuiltinOwner) return fail("\"odin\" is the built-in tools' owner");
	Json def;
	std::string why;
	Json given = tool.definition.is_object() ? tool.definition : Json::object();
	if (!given.has("name")) given.set("name", tool.name);
	if (!normalize_definition(given, def, why)) return fail(why);
	tool.name = def["name"].as_string();
	tool.definition = std::move(def);
	for (Tool& existing : tools_) {
		if (existing.name != tool.name) continue;
		if (existing.owner != tool.owner) return fail("the tool name " + tool.name + " is " + existing.owner + "'s");
		existing = std::move(tool);
		++revision_;
		return true;
	}
	tools_.push_back(std::move(tool));
	++revision_;
	return true;
}

bool ToolRegistry::remove(std::string_view name) {
	const auto it = std::find_if(tools_.begin(), tools_.end(), [&](const Tool& t) { return t.name == name && t.owner != kBuiltinOwner; });
	if (it == tools_.end()) return false;
	tools_.erase(it);
	++revision_;
	return true;
}

size_t ToolRegistry::remove_owner(std::string_view owner) {
	if (owner == kBuiltinOwner) return 0;
	const size_t n = std::erase_if(tools_, [&](const Tool& t) { return t.owner == owner; });
	if (n) ++revision_;
	return n;
}

bool ToolRegistry::replace_dynamic(const Json& listed) {
	const std::string before = dynamic_list()["tools"].dump();
	std::erase_if(tools_, [](const Tool& t) { return t.owner != kBuiltinOwner; });
	for (const Json& def : listed["tools"].items()) {
		Tool t;
		t.owner = def["owner"].as_string();
		t.name = def["name"].as_string();
		Json clean = def;
		// "owner" is the editor's bookkeeping, not part of an MCP tool definition
		Json::Object members;
		for (const auto& [k, v] : clean.members())
			if (k != "owner") members.emplace_back(k, v);
		t.definition = Json(std::move(members));
		if (t.owner.empty() || t.owner == kBuiltinOwner || builtin(t.name)) continue; // a built-in's name is never taken
		add(std::move(t));
	}
	return before != dynamic_list()["tools"].dump();
}

const Tool* ToolRegistry::find(std::string_view name) const {
	for (const Tool& t : tools_) {
		if (t.name == name) return &t;
	}
	return nullptr;
}

std::vector<std::string> ToolRegistry::names() const {
	std::vector<std::string> out;
	for (const Tool& t : tools_) out.push_back(t.name);
	return out;
}

Json ToolRegistry::list() const {
	Json list = Json::array();
	for (const Tool& t : tools_)
		if (t.owner == kBuiltinOwner) list.push(t.definition);
	for (const Tool& t : tools_)
		if (t.owner != kBuiltinOwner) list.push(t.definition);
	return Json::object({ { "tools", std::move(list) } });
}

Json ToolRegistry::dynamic_list() const {
	Json list = Json::array();
	for (const Tool& t : tools_) {
		if (t.owner == kBuiltinOwner) continue;
		Json def = t.definition;
		def.set("owner", t.owner);
		list.push(std::move(def));
	}
	return Json::object({ { "tools", std::move(list) }, { "revision", static_cast<double>(revision_) } });
}

ToolRegistry& editor_tools() {
	static ToolRegistry r; // the run-time tools only: the built-ins are the IPC methods of the bridge
	return r;
}

RemoteAllowlist RemoteAllowlist::with_defaults() {
	RemoteAllowlist a;
	static const char* const kMethods[] = { "ping", "request_approval", "editor_state", "open_file", "show_diff", "mark_for_review", "add_place",
		"set_status", "ask_user", "run_targets", "run_logs", "docker_containers", "pipeline_status", "job_log", "mr_list", "mr_detail", "mr_threads",
		"run_start", "run_stop", "run_restart", "remember", "save_clip", "browser_open", "browser_reload", "browser_screenshot", "browser_console",
		"browser_network_errors", "browser_dom_query", "browser_click", "browser_type", "delegate", "delegation_wait", "delegation_status",
		"delegation_cancel", "run_flow", "flow_wait", "message_agent", "reply", "inbox_agent", "queue_task", "queue_status", "search_scope_get",
		"search_scope_set", "editor_commands", "run_editor_command", "open_git", "open_view", "team_list", "engines_list", "workflow_get",
		"teammate_set", "teammate_create", "workflow_set", "claims_list", "claim_files", "session_lanes", "session_fanout",
		// the code graph (src/graph): read-only
		"graph_query", "graph_node", "graph_neighbors", "graph_path", "graph_callers", "graph_callees", "graph_importers", "graph_tests",
		"graph_outline", "graph_community", "graph_report", "graph_stats", "graph_god_nodes",
		// the run-time tools (a plugin's): listed and called through these two
		kListMethod, kCallMethod };
	for (const char* m : kMethods) a.methods_.insert(m);
	return a;
}

bool RemoteAllowlist::allowed(std::string_view method) const { return methods_.find(method) != methods_.end(); }

void RemoteAllowlist::disallow(std::string_view method) {
	if (const auto it = methods_.find(method); it != methods_.end()) methods_.erase(it);
}

RemoteAllowlist& remote_allowlist() {
	static RemoteAllowlist a = RemoteAllowlist::with_defaults();
	return a;
}

} // namespace ed::mcp
