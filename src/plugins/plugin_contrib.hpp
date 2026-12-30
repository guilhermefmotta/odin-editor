// The plugins' contributions in effect, as the editor's loaders read them (docs/plans/plugins.md, G1):
// the plugin manager (plugin_manager.cpp) puts an enabled plugin's servers, adapters, run targets,
// flows and routines here, tagged with its id, and takes them out when it is disabled or removed; the
// loaders add them to their own (the LSP manager's servers, the debugger's adapters, the Run targets,
// the flows, the routines) and the engines hand the MCP servers to every session they start (Claude
// Code: --mcp-config; ACP: session/new's mcpServers). Nothing here edits another tool's files.
//
// Process-wide and thread-safe: the Run targets and the engines read it from worker threads.
#pragma once

#include "core/json.hpp"
#include "plugins/manifest.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace ed::plugins {

namespace fs = std::filesystem;

// one enabled plugin's contributions the loaders read (commands resolved against its folder)
struct Live {
	std::string owner; // the plugin's id
	std::string name;  // its name (where a loader says where a thing comes from)
	fs::path dir;      // its folder
	std::vector<LspServer> lsp;
	std::vector<LanguageDecl> languages; // the extensions of the languages it adds (its servers')
	std::vector<DapAdapter> dap;
	std::vector<RunTarget> run;
	std::vector<McpServer> mcp;
	std::vector<fs::path> flow_dirs; // folders of its flow files
	fs::path routines;               // its routines.toml ("" none)
};

// the plugin's contributions replaced (an empty Live but its owner: taken out)
void set_live(Live live);
void clear_live(std::string_view owner);
void clear_all_live();
// a copy of every plugin's, in the order they were set
std::vector<Live> live();
// changes on every set / clear (a loader can tell it has the latest)
uint64_t live_generation();

// "bin/server" (a path inside the plugin) -> <dir>/bin/server; a bare program name stays (the PATH);
// "${plugin}" anywhere -> the plugin's folder
std::string resolve_command(const fs::path& dir, std::string_view command);
std::vector<std::string> resolve_args(const fs::path& dir, const std::vector<std::string>& args);

// the plugins' MCP servers for a session: Claude Code's --mcp-config ({"mcpServers": {...}}; "" none)
std::string claude_mcp_config();
// ACP's McpServer[] ({name, command, args, env: [{name, value}]})
Json acp_mcp_servers();
// the pure parts (tests)
std::string claude_mcp_config(const std::vector<Live>& all);
Json acp_mcp_servers(const std::vector<Live>& all);

} // namespace ed::plugins
