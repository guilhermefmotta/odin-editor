// The MCP tools of the live file claims (workspace/claims, workspace/claims_center), as
// mcp/mcp_server lists them: header-only, so every target that builds the MCP server has them
// without another source file. Their handlers are in the editor (ClaimsCenter::dispatch).
#pragma once

#include "core/json.hpp"

#include <array>
#include <string_view>

namespace ed::claims {

inline constexpr std::array<std::string_view, 2> kToolNames = { "claims_list", "claim_files" };

inline bool is_tool(std::string_view name) {
	for (std::string_view t : kToolNames) {
		if (t == name) return true;
	}
	return false;
}

// appends the tool definitions to a tools/list array
inline void add_tools(Json& list) {
	auto prop = [](const char* type, const char* description) { return Json::object({ { "type", type }, { "description", description } }); };
	auto tool = [](const char* name, const char* title, const char* description, Json input, bool read_only) {
		return Json::object({ { "name", name }, { "title", title }, { "description", description }, { "inputSchema", std::move(input) },
			{ "annotations", Json::object({ { "readOnlyHint", read_only }, { "openWorldHint", false } }) } });
	};
	list.push(tool("claims_list", "Files other bots are editing",
		"Which files of this folder other bots (sessions of this or another Odin workspace or window) are editing right now, who "
		"and since when. A bot editing a file claims it until its turn ends; editing a claimed file is warned, asked or held "
		"until the other bot is done (Odin's overlap setting). Check before a long or wide edit.",
		Json::object({ { "type", "object" },
			{ "properties", Json::object({ { "path", prop("string", "Only under this folder (default: your folder's repository)") } }) } }),
		true));
	Json paths = Json::object({ { "type", "array" }, { "items", Json::object({ { "type", "string" } }) }, { "description", "The files (paths)" } });
	list.push(tool("claim_files", "Claim files before editing",
		"Reserve files you are about to edit for the rest of your turn, so other bots wait or are warned instead of editing them "
		"at the same time. Files another bot already claims are listed back, not claimed.",
		Json::object({ { "type", "object" }, { "properties", Json::object({ { "paths", std::move(paths) } }) }, { "required", Json::array({ "paths" }) } }), false));
}

} // namespace ed::claims
