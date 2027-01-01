// The MCP tools of the code graph (src/graph, docs/graph.md), as mcp/mcp_server lists them:
// header-only, so every target that builds the MCP server has them without another source file.
// Their handlers are in the editor (graph/editor/graph_service: GraphService::dispatch). All
// read-only, answered from the graph of the caller's workspace (the folder it works in).
#pragma once

#include "core/json.hpp"

#include <array>
#include <string_view>

namespace ed::graph {

inline constexpr std::array<std::string_view, 13> kToolNames = { "graph_query", "graph_node", "graph_neighbors", "graph_path",
	"graph_callers", "graph_callees", "graph_importers", "graph_tests", "graph_outline", "graph_community", "graph_report",
	"graph_stats", "graph_god_nodes" };

inline bool is_tool(std::string_view name) {
	for (std::string_view t : kToolNames) {
		if (t == name) return true;
	}
	return false;
}

// appends the tool definitions to a tools/list array
inline void add_tools(Json& list) {
	auto prop = [](const char* type, const char* description) { return Json::object({ { "type", type }, { "description", description } }); };
	auto schema = [](std::initializer_list<Json::Member> properties, std::initializer_list<const char*> required) {
		Json s = Json::object({ { "type", "object" }, { "properties", Json::object(properties) } });
		if (required.size() > 0) {
			Json r = Json::array();
			for (const char* k : required) r.push(k);
			s.set("required", std::move(r));
		}
		return s;
	};
	auto tool = [](const char* name, const char* title, const char* description, Json input) {
		return Json::object({ { "name", name }, { "title", title }, { "description", description }, { "inputSchema", std::move(input) },
			{ "annotations", Json::object({ { "readOnlyHint", true }, { "openWorldHint", false } }) } });
	};
	list.push(tool("graph_query", "Ask the code graph",
		"Answer a question about the workspace's code from its knowledge graph (Odin's native graphify: every file's functions, "
		"classes, calls, imports and inheritance, grouped into communities): the relevant nodes and edges with file:line, within a "
		"token budget. Ask it BEFORE grep or reading many files to learn how the code fits together (\"how does auth reach the "
		"database\", \"what handles payments\").",
		schema({ { "question", prop("string", "The question, in words") }, { "budget", prop("integer", "Tokens of answer at most (default 2000)") },
				   { "mode", prop("string", "\"bfs\" (default: the neighbourhood) or \"dfs\" (follow one chain deep)") },
				   { "depth", prop("integer", "Hops from the matched nodes, 1-6 (default 3)") } },
			{ "question" })));
	list.push(tool("graph_node", "Graph: a node", "One node of the code graph (a file, function, class...): where it is (file:line), its kind, community and degree.",
		schema({ { "label", prop("string", "Its name (\"Client\", \"get\", \"src/app.ts\"; \"file.py::Name\" to pick one)") } }, { "label" })));
	list.push(tool("graph_neighbors", "Graph: neighbours", "The nodes linked to one node, with the relation (calls, contains, imports_from, inherits, uses...) and its certainty.",
		schema({ { "label", prop("string", "The node's name") }, { "relation", prop("string", "Only this relation (\"calls\")") } }, { "label" })));
	list.push(tool("graph_path", "Graph: path between two nodes", "The shortest chain of relations from one node to another (how A reaches B).",
		schema({ { "from", prop("string", "The first node's name") }, { "to", prop("string", "The last node's name") } }, { "from", "to" })));
	list.push(tool("graph_callers", "Graph: callers", "What calls a function or method (file:line lines), to the depth asked: the impact of changing it.",
		schema({ { "symbol", prop("string", "The function / method name") }, { "depth", prop("integer", "Levels of callers (default 1)") } }, { "symbol" })));
	list.push(tool("graph_callees", "Graph: callees", "What a function or method calls (file:line lines), to the depth asked.",
		schema({ { "symbol", prop("string", "The function / method name") }, { "depth", prop("integer", "Levels (default 1)") } }, { "symbol" })));
	list.push(tool("graph_importers", "Graph: importers", "The files that import a file or module.",
		schema({ { "file", prop("string", "The file (path relative to the workspace) or module name") } }, { "file" })));
	list.push(tool("graph_tests", "Graph: tests of", "The tests that exercise a symbol or a file (test files and functions linked to it).",
		schema({ { "target", prop("string", "A symbol or a file") } }, { "target" })));
	list.push(tool("graph_outline", "Graph: outline of a file", "The definitions of a file (classes, functions, methods) with their lines, from the graph.",
		schema({ { "file", prop("string", "The file (path relative to the workspace)") } }, { "file" })));
	list.push(tool("graph_community", "Graph: a community", "The members of one community (a cluster of code that belongs together) of the graph.",
		schema({ { "id", prop("integer", "The community's number (graph_report lists them)") } }, { "id" })));
	list.push(tool("graph_report", "Graph: report",
		"The workspace graph's report (GRAPH_REPORT.md): size, god nodes (core abstractions), surprising connections, the communities "
		"and suggested questions. A good first read of an unknown repository.",
		schema({}, {})));
	list.push(tool("graph_stats", "Graph: stats", "The size of the workspace's code graph (files, nodes, edges, communities) and when it was built.", schema({}, {})));
	list.push(tool("graph_god_nodes", "Graph: god nodes", "The most connected nodes of the graph: the code's core abstractions.",
		schema({ { "top", prop("integer", "How many (default 10)") } }, {})));
}

} // namespace ed::graph
