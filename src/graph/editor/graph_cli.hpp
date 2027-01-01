// `odin-editor graphify ...`: graphify's command line on Odin's native code graph (src/graph), no
// window, no Python. The same files in the same place as `graphify`:
//
//   odin-editor graphify [path] [--out dir]       graph.json + GRAPH_REPORT.md into <path>/graphify-out
//   odin-editor graphify update|extract [path]    the same (graphify's AST-only rebuild)
//   odin-editor graphify query "<question>" [--dfs] [--budget N] [--depth N] [--graph path]
//   odin-editor graphify path "<from>" "<to>" [--graph path]
//   odin-editor graphify explain "<node>" [--graph path]
//   odin-editor graphify stats|report|gods [--graph path]
//
// GRAPHIFY_OUT (graphify's) names the output folder too. docs/graph.md.
#pragma once

namespace ed::graph {

// argv[0] is the program, argv[1] "graphify" (or "--graphify"); the exit code
int run_cli(int argc, char** argv);

} // namespace ed::graph
