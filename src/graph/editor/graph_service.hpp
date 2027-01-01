// The code graph in the editor (docs/graph.md): every local workspace root gets its graph (src/graph,
// the native port of graphify), built in the background, kept up to date, asked by the bots.
//
//   - Built when a workspace opens (each local root; remote ones are not read yet), on a thread of its
//     own (never the UI, never the editor's small worker pool), within the workspace's search scope
//     and [graph] max_files; [graph] enabled = false turns it off.
//   - Kept in <config>/graph/<root-hash>/ (graph.json + GRAPH_REPORT.md, graphify's files; never in the
//     repository): read back at start so the first answer is at once, then built again.
//   - Up to date: a file saved in the editor, a bot's edit recorded in the workspace's ledger
//     (WorkspaceChanges) or a question to a graph older than a while builds it again (debounced; a
//     full AST pass: seconds on a big repository).
//   - The MCP tools graph_* (graph/editor/graph_tools.hpp) are answered here, from the graph of the
//     folder the calling session works in (a folder with no graph yet: built first, the answer waits).
//   - Sessions are told a graph exists (context_note) in the instructions Odin gives every engine.
#pragma once

#include "core/ipc.hpp"
#include "core/json.hpp"
#include "graph/graph.hpp"

#include <filesystem>
#include <memory>
#include <string>

namespace ed {
class EditorApp;
}

namespace ed::graph {

class GraphService {
public:
	static GraphService& of(EditorApp& app);
	void init();
	void shutdown();

	// graph_* MCP calls; false: not one of them
	bool dispatch(const std::string& method, const Json& params, ipc::Server::Reply reply);

	// the graph of the root that holds `folder` (the deepest), null when none is built yet
	std::shared_ptr<const Result> result_for(const std::filesystem::path& folder) const;
	// what a session working in `folder` is told about the graph ("" no graph there)
	std::string context_note(const std::filesystem::path& folder) const;
	// builds (again) the graph of `root` in the background
	void rebuild(const std::filesystem::path& root);
	// where a root's graph is kept
	static std::filesystem::path store_dir(const std::filesystem::path& root);

	// EDITOR_RUN graph:... (tests): "dump" (each root's state on stderr), "rebuild"
	void test(const std::string& what);

	struct Impl;

private:
	explicit GraphService(EditorApp& app);
	std::unique_ptr<Impl> impl_;
};

} // namespace ed::graph
