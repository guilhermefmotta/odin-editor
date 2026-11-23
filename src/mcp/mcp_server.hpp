// `custom_editor --mcp`: a Model Context Protocol server on stdin / stdout that
// Claude Code starts (the editor's plugin declares it). It gives Claude tools to
// work WITH the editor the user is looking at: what is open, open a file at a
// range, show a diff, mark files for review, add a place, show a status, ask the
// user a question. It holds no state: every call goes to the running editor over
// the local IPC channel (core/ipc.hpp). With no editor running, the tools answer
// so (as a tool error), never failing the session.
//
// Protocol: JSON-RPC 2.0, one message per line (MCP stdio transport), versions
// 2025-06-18 / 2025-03-26 / 2024-11-05. Only the protocol goes to stdout.
#pragma once

#include "core/json.hpp"

#include <optional>
#include <string>
#include <string_view>

namespace ed::mcp {

// what the tools reach: the editor (an IPC client in the real server, a fake in the tests)
class EditorLink {
public:
	virtual ~EditorLink() = default;
	// the editor's result, or nullopt with `error`
	virtual std::optional<Json> call(const std::string& method, const Json& params, std::string& error) = 0;
};

class Server {
public:
	explicit Server(EditorLink& editor, std::string session_key = {}, std::string cwd = {});
	// one incoming line; the response line, or nullopt (a notification, or nothing to say)
	std::optional<std::string> handle(std::string_view line);
	// the tool definitions (tools/list)
	static Json tools();

private:
	Json call_tool(const std::string& name, const Json& arguments);

	EditorLink& editor_;
	std::string session_key_, cwd_;
};

// the process: reads stdin until it closes; returns the exit code
int run_stdio();

} // namespace ed::mcp
