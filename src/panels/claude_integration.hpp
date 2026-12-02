// The editor's Claude Code plugin: hooks (Stop, SubagentStop, Notification)
// that append one JSON line per call to <config>/claude-events.jsonl, which the
// "Claude" panel shows. It is installed with Claude Code's own CLI, from a
// local marketplace the editor writes in <config>/claude-plugin/:
//   claude plugin marketplace add <config>/claude-plugin
//   claude plugin install odin@odin
// and removed the same way (uninstall, then marketplace remove when the editor
// added it). The user's settings are never edited by the editor itself.
// Before the rename to Odin the plugin was custom-editor-events@custom-editor: an
// install (the quiet update once per version included) uninstalls that one through
// the same CLI once the new one is in.
#pragma once

#include <filesystem>
#include <functional>
#include <string>

namespace ed::panels {

namespace fs = std::filesystem;

inline constexpr const char* kMarketplace = "odin";
inline constexpr const char* kPlugin = "odin";
// the names before the rename (removed by an install, never installed again)
inline constexpr const char* kLegacyMarketplace = "custom-editor";
inline constexpr const char* kLegacyPlugin = "custom-editor-events";
// raised whenever the plugin's files change: an installed older version is updated at startup
inline constexpr const char* kPluginVersion = "2.0.0";

// a marketplace / plugin named `name` in the output of `claude plugin marketplace list` (a line
// that starts with it, after its bullet; another name that merely contains it does not count)
bool cli_lists(const std::string& output, std::string_view name);

fs::path events_log();   // <config>/claude-events.jsonl
fs::path plugin_root();  // <config>/claude-plugin (the local marketplace)

// the plugin's files, written (again) under plugin_root(); the hook scripts carry
// the log's path. Returns false when they cannot be written.
bool write_plugin_files();
// the hook script's text for this platform (for the tests: ≤ 100 lines)
std::string hook_script();
// what Claude is told at the start of every session while an editor runs (SessionStart's
// additionalContext, ≤ 12 lines)
std::string session_context();
// the SessionStart hook's script: prints the context as hook JSON when an editor runs, else nothing
std::string session_start_script();
// the plugin's .mcp.json: the editor's own program as the MCP server (`<exe> --mcp`)
std::string mcp_json(const fs::path& exe);

struct IntegrationState {
	bool installed = false;
	bool offered = false;          // asked once, at a first start
	bool marketplace_added = false; // by the editor (removed again on uninstall)
	std::string version;            // the plugin version installed
	std::string exe;                // the program its MCP server runs
	std::string attempted;          // a version the quiet update already tried (no retry every start)
	std::string agents;             // the hash of the teammates the installed plugin publishes
};
// The editor's teammates its plugin publishes (agents/<id>.md), so the terminal's `claude` has them
// too (named odin:<id>). Given by the Team; empty: none.
void set_plugin_agents(std::function<std::vector<std::pair<std::string, std::string>>()> provider);
// The editor's own skills its plugin publishes (skills/<name>/<file>: path under skills/, text), so
// Claude Code has them as odin:<name>. Given by the hub; empty: none.
void set_plugin_skills(std::function<std::vector<std::pair<std::string, std::string>>()> provider);
// the hash of the teammates and skills: the plugin is updated when it changes
std::string plugin_agents_hash();
IntegrationState load_integration_state();
void save_integration_state(const IntegrationState& state);

// Blocking (run them on a worker): the `claude` CLI calls. `log` gets what ran and its output.
bool install_integration(std::string& log);
bool uninstall_integration(std::string& log);
// installed, but an older version or another program path: install again (an update)
bool integration_outdated(const IntegrationState& state);
// installed by this version, but its MCP server runs another copy of the program (moved, a new download)
bool integration_moved(const IntegrationState& state);

// ---- the plugin on a remote host (docs/remote.md, phase 2) ----
// Installed by the remote's own `claude` into the remote's ~/.claude (the local one is never
// touched), from a marketplace written in <remote home>/.odin-server/claude-plugin; its
// MCP server is the remote server's `--mcp`, its hooks log there. Same consent as the local one:
// offered once per host, then updated quietly once per plugin version. The state of each host is
// kept here: <config>/remote/claude-integration/<host>.json. Blocking (worker threads: the files
// and the CLI go through the remote routing).
fs::path remote_integration_file(const std::string& target_key);
IntegrationState load_integration_state(const fs::path& file);
void save_integration_state(const IntegrationState& state, const fs::path& file);
// `home`: the remote home as an editor path ("ssh://acme-dev/home/alice"); `server_exe`: the remote
// server's executable there
bool install_remote_integration(const std::string& target_key, const fs::path& home, const std::string& server_exe, std::string& log);
// the plugin of this version is on that host (its sessions then need no --mcp-config)
bool remote_integration_current(const std::string& target_key);

// one line in the log from the editor itself, for the sessions it runs (a turn ended: "Stop";
// it waits for an answer: "Notification"): the panel works even when the plugin does not load
void append_event(const std::string& session, const std::string& cwd, const std::string& event, std::string message = {});

// keeps the log small: when it is over `max_bytes`, its last half is kept
void trim_events_log(size_t max_bytes = 2 * 1024 * 1024);

} // namespace ed::panels
