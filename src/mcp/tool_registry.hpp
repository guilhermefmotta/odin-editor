// The MCP tools bots can call (docs/plans/plugins.md G4): data, not a fixed whitelist.
//
//   - The built-in tools (owner "odin"): mcp::Server::tools()' list. A call goes to the editor's IPC
//     method of the same name (src/app/editor_bridge.cpp), as before.
//   - Tools added at run time (a plugin's, P4): a definition and a handler in the running editor
//     (editor_tools()). The `--mcp` server asks the editor for them (IPC "mcp_tools") when it lists
//     its tools, and forwards their calls ("mcp_tool_call" { name, arguments }) to the editor, which
//     runs the handler (a plugin's: through the plugin host). With no editor running, the built-ins
//     only.
//   - The remote allowlist (what a remote's MCP server may ask this editor, editor_bridge.cpp): data
//     too, the built-in methods plus what is allowed at run time.
//
// Pure code (no Raven): unit-tested (tests/unit_mcp.cpp, tests/unit_contrib.cpp).
#pragma once

#include "core/json.hpp"

#include <cstdint>
#include <functional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace ed::mcp {

inline constexpr const char* kBuiltinOwner = "odin";
// the editor's IPC methods of run-time tools
inline constexpr const char* kListMethod = "mcp_tools";     // -> { tools: [ definition + "owner" ], revision }
inline constexpr const char* kCallMethod = "mcp_tool_call"; // { name, arguments, session?, cwd? } -> the tool's result

// what a run-time tool's call answers: { text, is_error } or { image, mime, text } (as the bridge's
// methods do), or an MCP result ({ content: [...], isError }) as it is
using ToolReply = std::function<void(Json result)>;
using ToolHandler = std::function<void(const Json& arguments, const Json& context, ToolReply reply)>;

struct Tool {
	std::string name;   // [A-Za-z0-9_-], 1..64
	std::string owner;  // "odin" (built-in), a plugin's id
	Json definition;    // the tools/list entry: { name, title, description, inputSchema, annotations }
	ToolHandler handler; // run-time tools: runs a call (unset: the built-in IPC method `name`)
};

bool valid_tool_name(std::string_view name);
// a definition from what a plugin gives ({ name, title?, description, inputSchema? / input_schema?,
// readOnly? }), made complete: an object inputSchema, annotations; false with `error`
bool normalize_definition(const Json& given, Json& out, std::string& error);

class ToolRegistry {
public:
	// the built-in tools only (Server::tools())
	static ToolRegistry with_builtins();
	// adds or replaces a tool of the same owner; false (with `error`) for a bad one, or a name another
	// owner has (a built-in's name is never taken)
	bool add(Tool tool, std::string* error = nullptr);
	bool remove(std::string_view name);
	size_t remove_owner(std::string_view owner);
	// the run-time tools again from the editor's "mcp_tools" answer (the built-ins kept); true when
	// that list changed
	bool replace_dynamic(const Json& listed);

	const Tool* find(std::string_view name) const;
	bool has(std::string_view name) const { return find(name) != nullptr; }
	bool builtin(std::string_view name) const;
	std::vector<std::string> names() const;
	size_t size() const { return tools_.size(); }
	uint64_t revision() const { return revision_; }
	// tools/list's result: { tools: [definitions] } (built-ins first, then the run-time ones as added)
	Json list() const;
	// the run-time ones only, each definition with its "owner" (the editor's "mcp_tools" answer)
	Json dynamic_list() const;

private:
	std::vector<Tool> tools_;
	uint64_t revision_ = 0;
};

// the running editor's registry: the run-time tools (UI thread)
ToolRegistry& editor_tools();

// What a remote may ask this editor (its MCP server's calls through the connection): the MCP tools,
// not the local daemon's inbox / routine methods. Built-in list + run-time additions.
class RemoteAllowlist {
public:
	static RemoteAllowlist with_defaults();
	bool allowed(std::string_view method) const;
	void allow(std::string method) { methods_.insert(std::move(method)); }
	void disallow(std::string_view method);
	const std::set<std::string, std::less<>>& methods() const { return methods_; }

private:
	std::set<std::string, std::less<>> methods_;
};

RemoteAllowlist& remote_allowlist();

} // namespace ed::mcp
