// Slash commands and MCP servers as data (no process, no widgets: unit tested in
// tests/unit_engines.cpp). An engine lists its commands (engine::Command); the editor knows which
// ones need a terminal UI that a headless session cannot show and does those itself:
//
//   Claude Code, headless (`claude -p`, stream-json), as checked against 2.1.337:
//     run by the CLI, their answer in the chat   /compact /context /usage (/cost) /model <name>
//                                                /config key=value /rename /init /review…, skills,
//                                                the user's and the plugins' commands
//     refused ("isn't available in this environment")  /login /permissions /status /resume /plugin
//     a summary only, no actions                 /mcp ("Use /mcp in the terminal")
//     removed                                    /agents
//   so the editor maps: /mcp -> Connectors (its reconnect / enable / disable through control
//   requests), /login -> the sign-in, /permissions -> the approval rules, /agents -> Team,
//   /plugin -> packs & plugins, /config (no arguments) -> Settings › AI, /model (no arguments) ->
//   the model popup, /resume -> the session switcher, /status /cost /context /usage -> the status
//   sheet, /clear -> a new session (the CLI's own /clear swaps the session id under the editor).
//   Anything else, known or not, is sent as typed: the engine decides.
#pragma once

#include "core/json.hpp"
#include "engine/engine.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace ed::engine::slash {

// "/mcp reconnect sentry" -> {"mcp", "reconnect sentry"}; ok = false when the text is not a
// command ("/usr/bin is…", "hello", "/")
struct Invocation {
	bool ok = false;
	std::string name, args;
};
Invocation parse(std::string_view text);

// The commands of a Claude Code handshake (`commands` of the initialize answer, the
// commands_changed message): [{name, description, argumentHint, builtin, aliases, plugin}]
std::vector<Command> from_claude(const Json& commands);
// names only (the init line's slash_commands); `terminal`: its terminal_slash_commands
std::vector<Command> from_names(const Json& names, const Json& terminal = Json());
// an ACP agent's available_commands_update: [{name, description, input: {hint}}]
std::vector<Command> from_acp(const Json& available);

// What the editor does itself for Claude Code (see the top of this file)
std::vector<Command> claude_builtin();
// What the editor does for any engine: a new session, the model popup, the session switcher, and
// the sign-in when the engine has one (`login`)
std::vector<Command> editor_common(bool login);

// a profile's login hint as a command line: "codex login  (or OPENAI_API_KEY)" -> {codex, login};
// "" -> {} (the words before two spaces or a parenthesis)
std::vector<std::string> login_argv(std::string_view hint);

// The engine's list with what the editor knows: a command both have takes the editor's kind and
// target (the engine's description stays, unless it has none or says "(removed)"); the editor's
// that the engine does not list are added. Names starting with "_" are the engine's internals: left out.
std::vector<Command> merge(const std::vector<Command>& engine_list, const std::vector<Command>& known);

// What typing `text` and Enter does
struct Route {
	enum class Action {
		Send,     // as typed (a turn): passthrough, an unknown command, not a command
		Ui,       // the editor's UI: `ui`, with `args`
		Terminal, // the engine's own terminal UI
	};
	Action action = Action::Send;
	std::string ui, name, args;
};
Route route(std::string_view text, const std::vector<Command>& commands);

// The composer's list for what was typed after "/": names and aliases matching it fuzzy (core/fuzzy,
// fzf's score: a name starting with it first), then descriptions containing it; at most `max`
std::vector<const Command*> filter(const std::vector<Command>& commands, std::string_view query, size_t max = 60);
// one row of that list: "/compact <instructions>  —  Free up context…"
std::string row_text(const Command& c, size_t width = 110);

// ---- MCP servers ----

// mcp_status's answer {mcpServers: [{name, status, error, error_code, transport, scope, tools: [{name}], serverInfo}]}
std::vector<McpServerState> mcp_from_status(const Json& response);
// an init line's {mcp_servers: [{name, status, source}], tools: ["mcp__<server>__<tool>"]}
std::vector<McpServerState> mcp_from_init(const Json& init_line);
// "plugin:sentry:sentry" -> "plugin_sentry_sentry": the server's name as its tools write it
std::string tool_prefix(std::string_view server);
// "plugin:sentry:sentry" -> "sentry": what the chat calls it
std::string display_name(std::string_view server);
// "connected", "failed", "needs sign-in", "connecting", "disabled" ("" -> "not reported")
std::string status_label(std::string_view status);
// a server waits for the user (needs-auth)
inline bool needs_auth(std::string_view status) { return status == "needs-auth"; }
// "/mcp reconnect sentry" -> {"reconnect", "sentry"}; empty verb: just the list
struct McpArgs {
	std::string verb, server;
};
McpArgs mcp_args(std::string_view args);

} // namespace ed::engine::slash
