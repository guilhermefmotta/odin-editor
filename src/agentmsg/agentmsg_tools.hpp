// The MCP tools of agent-to-agent messages and queues (docs/flows.md, "Agent messages & queues"),
// as mcp/mcp_server lists them: header-only, so every target that builds the MCP server has them
// without another source file. Their handlers are in the editor (agentmsg/agentmsg_center).
#pragma once

#include "core/json.hpp"

#include <array>
#include <string_view>

namespace ed::agentmsg {

inline constexpr std::array<std::string_view, 5> kToolNames = { "message_agent", "reply", "inbox_agent", "queue_task", "queue_status" };

inline bool is_tool(std::string_view name) {
	for (std::string_view t : kToolNames) {
		if (t == name) return true;
	}
	return false;
}

// appends the tool definitions to a tools/list array
inline void add_tools(Json& list) {
	auto prop = [](const char* type, const char* description) { return Json::object({ { "type", type }, { "description", description } }); };
	auto schema = [](Json properties, std::initializer_list<const char*> required) {
		Json req = Json::array();
		for (const char* r : required) req.push(r);
		Json s = Json::object({ { "type", "object" }, { "properties", std::move(properties) } });
		if (req.size() > 0) s.set("required", std::move(req));
		return s;
	};
	auto tool = [](const char* name, const char* title, const char* description, Json input, bool read_only) {
		return Json::object({ { "name", name }, { "title", title }, { "description", description }, { "inputSchema", std::move(input) },
			{ "annotations", Json::object({ { "readOnlyHint", read_only }, { "openWorldHint", false } }) } });
	};
	Json files = Json::object({ { "type", "array" }, { "items", Json::object({ { "type", "string" } }) }, { "description", "Files it should look at (paths)" } });
	list.push(tool("message_agent", "Message a teammate",
		"Send a message to another teammate (a question, a request, a file or a diff to look at). It goes to that teammate's running "
		"session when it has one (as a turn of its own, your name on it), else into its queue: a session starts for it on ITS "
		"engine and model (Claude, Codex, Gemini...) when it is free. The user sees the thread in the chat. With expect_reply the "
		"answer comes back to your session as a turn (`reply`, or the teammate's final report). Loops are limited: chain depth, a "
		"budget per conversation, a rate limit.",
		schema(Json::object({ { "to", prop("string", "The teammate's id (\"revi\", \"backend\")") }, { "text", prop("string", "The message, self-contained") },
				   { "files", std::move(files) }, { "expect_reply", prop("boolean", "You want an answer back (default false)") } }),
			{ "to", "text" }),
		false));
	list.push(tool("reply", "Reply to a message",
		"Answer a message another teammate sent you (its id is in the message: \"Message m3 from ...\"). The answer goes to the "
		"sender's session (or its queue when that session ended).",
		schema(Json::object({ { "message_id", prop("string", "The message's id (\"m3\")") }, { "text", prop("string", "Your answer") } }), { "message_id", "text" }),
		false));
	list.push(tool("inbox_agent", "Your messages",
		"The messages other teammates sent you: those waiting for your reply first, then the newest others, with their ids.",
		schema(Json::object(), {}), true));
	Json priority = Json::object({ { "type", "string" }, { "enum", Json::array({ "low", "normal", "high", "urgent" }) },
		{ "description", "Its place in the queue (default normal: after the others of the same priority)" } });
	list.push(tool("queue_task", "Queue a task for a teammate",
		"Put a task in a teammate's queue (FIFO, one at a time by default): it starts as that teammate's own session, on its engine "
		"and model, when the teammate is free. Returns the task's id (queue_status follows it). The user can pause, reorder, "
		"reassign or cancel it in the Queue view.",
		schema(Json::object({ { "to", prop("string", "The teammate's id") }, { "task", prop("string", "What to do, self-contained") }, { "priority", std::move(priority) },
				   { "after", prop("string", "A task id (\"q4\") that must be done before this one starts") } }),
			{ "to", "task" }),
		false));
	list.push(tool("queue_status", "Queue status",
		"The teammates' queues: what runs, what waits (with ids, priority, who queued it, the owner), the results of the finished ones. "
		"A teammate's id for only its queue.",
		schema(Json::object({ { "teammate", prop("string", "Only this teammate's queue") } }), {}), true));
}

} // namespace ed::agentmsg
