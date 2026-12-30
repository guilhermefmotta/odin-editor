// The MCP tools a session's bot has for the other engines of its session (session/lanes_mcp.cpp), as
// mcp/mcp_server lists them: header-only, so every target that builds the MCP server has them without
// another source file.
#pragma once

#include "core/json.hpp"

#include <array>
#include <string_view>

namespace ed::session::lanes_tools {

inline constexpr std::array<std::string_view, 2> kToolNames = { "session_lanes", "session_fanout" };

inline bool is_tool(std::string_view name) {
	for (std::string_view t : kToolNames) {
		if (t == name) return true;
	}
	return false;
}

// appends the tool definitions to a tools/list array
inline void add_tools(Json& list) {
	auto tool = [](const char* name, const char* title, const char* description, Json input, bool read_only) {
		return Json::object({ { "name", name }, { "title", title }, { "description", description }, { "inputSchema", std::move(input) },
			{ "annotations", Json::object({ { "readOnlyHint", read_only }, { "openWorldHint", false } }) } });
	};
	list.push(tool("session_lanes", "This session's engines",
		"The AI engines this session runs on at the same time (Claude Code, Codex, Antigravity...), which one you are, what each does "
		"now, and what the others answered to the last message several of them got.",
		Json::object({ { "type", "object" }, { "properties", Json::object({}) } }), true));
	Json lanes = Json::object({ { "type", "array" }, { "items", Json::object({ { "type", "string" } }) },
		{ "description", "The engines to ask, by id (session_lanes lists them); all the others when left out" } });
	Json text = Json::object({ { "type", "string" }, { "description", "What they are asked. They have the conversation so far" } });
	list.push(tool("session_fanout", "Ask this session's other engines",
		"Send one message to other engines of this session, for a second opinion or to compare answers. It returns at once: their "
		"answers show side by side in the user's chat, and you are told them with your next message (session_lanes shows them when "
		"they are done). Refused in a turn that a message to several engines started.",
		Json::object({ { "type", "object" }, { "properties", Json::object({ { "lanes", std::move(lanes) }, { "text", std::move(text) } }) }, { "required", Json::array({ "text" }) } }),
		false));
}

} // namespace ed::session::lanes_tools
