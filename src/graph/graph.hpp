// Odin's code graph: a native C++ port of graphify (Graphify-Labs/graphify, Apache-2.0; NOTICE in
// docs/licenses.md). Same pipeline, same files, same answers, no Python:
//
//   detect() -> extract() -> build() -> cluster() -> analyze -> report() -> to_json()
//
// The data model is graphify's, field for field, so a graph.json written here is read by graphify
// (and the other way round): an undirected, non-multi graph in networkx node-link form
// ({"directed": false, "multigraph": false, "graph": {}, "nodes": [...], "links": [...]}).
// docs/plans/native-intelligence.md (N1, G1) is the plan; this header is the contract the parts
// are written against (extract*.cpp, build/cluster/analyze/report/export/query, service).
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ed::graph {

// ---- The data model (graphify's node and edge dicts) -------------------------------------------

// graphify's relation strings, as they appear in graph.json ("relation")
namespace rel {
inline constexpr const char* Contains = "contains";         // file -> top-level symbol
inline constexpr const char* Method = "method";             // class -> its method
inline constexpr const char* Calls = "calls";               // function -> function
inline constexpr const char* Imports = "imports";           // file -> module (no symbol)
inline constexpr const char* ImportsFrom = "imports_from";  // file -> file / symbol
inline constexpr const char* Inherits = "inherits";         // class -> base class
inline constexpr const char* Implements = "implements";     // class -> interface
inline constexpr const char* Uses = "uses";                 // symbol -> type it references
inline constexpr const char* IndirectCall = "indirect_call";// callback / method value
inline constexpr const char* Tests = "tests";               // test -> what it tests (Odin addition)
} // namespace rel

// graphify's confidence strings ("confidence")
namespace conf {
inline constexpr const char* Extracted = "EXTRACTED"; // read straight from the syntax tree
inline constexpr const char* Inferred = "INFERRED";   // name resolution across files
inline constexpr const char* Ambiguous = "AMBIGUOUS";
} // namespace conf

struct Node {
	std::string id;               // graphify's make_id(): normalized, stable across machines
	std::string label;            // "Client", "get()", "client.py"
	std::string file_type = "code"; // "code" | "document" | "paper" | "image" | "rationale" ...
	std::string source_file;      // relative to the scan root, '/' separators
	std::string source_location;  // "L42"
	int community = -1;           // set by cluster()
	// Odin additions (written to graph.json as extra keys, ignored by graphify)
	std::string kind;             // "file" | "function" | "method" | "class" | "struct" | "interface"
	                              // | "enum" | "constant" | "module" | "test"
	std::string language;         // "python", "cpp", ...
	int line = 0, end_line = 0;   // 1-based; line == number in source_location
	// every other key of the node in graph.json (graphify's _origin, metadata, norm_label...),
	// kept as (key, raw JSON value) so a graph read and written again loses nothing
	std::vector<std::pair<std::string, std::string>> extra;
};

struct Edge {
	std::string source, target;   // node ids
	std::string relation;         // rel::*
	std::string confidence = conf::Extracted;
	std::string source_file;
	std::string source_location;  // "L12"
	double weight = 1.0;
	double confidence_score = 1.0; // 1.0 EXTRACTED, graphify's INFERRED default 0.5..0.9
	std::string context;          // optional ("collection", "callback"...), "" when none
	std::vector<std::pair<std::string, std::string>> extra; // other keys, raw JSON (see Node)
};

// One extraction (a file, or a whole corpus after merge): graphify's {nodes, edges}
struct Extraction {
	std::vector<Node> nodes;
	std::vector<Edge> edges;
	std::vector<std::string> failed_sources; // files that did not parse
	size_t input_tokens = 0, output_tokens = 0; // always 0 for AST (graphify's report shows them)
};

// ---- The graph (graphify's nx.Graph: undirected, one edge per node pair) -----------------------

using NodeIndex = uint32_t;
inline constexpr NodeIndex kNoNode = 0xffffffffu;
inline constexpr uint32_t kNoEdge = 0xffffffffu;

class Graph {
public:
	// building (build.cpp)
	NodeIndex add_node(Node node);          // an existing id: attributes updated (networkx)
	void add_edge(Edge edge);               // endpoints must exist; a pair already linked keeps the
	                                        // new attributes (networkx add_edge on nx.Graph)
	// reading
	size_t node_count() const { return nodes_.size(); }
	size_t edge_count() const { return edges_.size(); }
	const std::vector<Node>& nodes() const { return nodes_; }
	std::vector<Node>& nodes() { return nodes_; }
	const std::vector<Edge>& edges() const { return edges_; }
	NodeIndex find(std::string_view id) const;      // kNoNode when absent
	const Node& node(NodeIndex i) const { return nodes_[i]; }
	Node& node(NodeIndex i) { return nodes_[i]; }
	// neighbours in insertion order (networkx's adjacency order): (neighbour, edge index)
	const std::vector<std::pair<NodeIndex, uint32_t>>& adjacent(NodeIndex i) const { return adj_[i]; }
	size_t degree(NodeIndex i) const { return adj_[i].size() + self_loop_[i]; } // networkx: a self-loop counts 2
	NodeIndex edge_source(uint32_t e) const { return edge_ends_[e].first; }
	NodeIndex edge_target(uint32_t e) const { return edge_ends_[e].second; }
	uint32_t edge_between(NodeIndex a, NodeIndex b) const; // kNoEdge when the pair is not linked

	// graph-level metadata written in graph.json's "graph" ({} for graphify; Odin adds built_at...)
	std::map<std::string, std::string> meta;

private:
	std::vector<Node> nodes_;
	std::vector<Edge> edges_;
	std::vector<std::pair<NodeIndex, NodeIndex>> edge_ends_;
	std::vector<std::vector<std::pair<NodeIndex, uint32_t>>> adj_;
	std::unordered_map<std::string, NodeIndex> by_id_;
	std::vector<uint8_t> self_loop_;
	std::unordered_map<uint64_t, uint32_t> by_pair_; // (min,max) -> edge index
};

// ---- detect (detect.cpp): the corpus -----------------------------------------------------------

struct DetectOptions {
	size_t max_files = 200000;
	bool respect_gitignore = true;          // .gitignore, .graphifyignore
	std::vector<std::string> exclude;       // extra glob patterns (the search scope's exclusions)
	std::function<bool(const std::string& rel)> include; // optional filter (search scope); null = all
};
struct Corpus {
	std::filesystem::path root;
	std::vector<std::string> code;          // relative paths, sorted
	std::vector<std::string> documents;     // .md .txt .rst ... (N4 semantic; counted in report)
	std::vector<std::string> papers;        // .pdf
	std::vector<std::string> images;
	size_t total_files = 0;
	size_t total_words = 0;
	std::string warning;                    // graphify's "corpus too small / too large" verdict
};
Corpus detect(const std::filesystem::path& root, const DetectOptions& options = {});
// the language of a file by its name ("python", "cpp", ... ; "" = not code the graph reads)
std::string language_of(std::string_view path);

// ---- extract (extract.cpp, extract_<lang>.cpp, resolve.cpp) ------------------------------------

// graphify's make_id(*parts): casefold, runs of non-word chars -> '_', collapse, strip
std::string make_id(std::initializer_list<std::string_view> parts);
std::string normalize_id(std::string_view s);

// One file, from its text (no disk access): nodes and EXTRACTED edges, plus the unresolved facts
// (calls, imports, bases by name) the corpus pass resolves. `rel` is the path relative to the root.
struct FileFacts;                          // defined in extract.hpp (internal)
Extraction extract_file(std::string_view rel, std::string_view language, std::string_view text);
// A whole corpus: every file (parallel, `threads` 0 = hardware), then the cross-file pass
// (imports resolved to files, calls and bases resolved to symbols: INFERRED edges), merged.
Extraction extract(const std::filesystem::path& root, const std::vector<std::string>& files,
	unsigned threads = 0);

// ---- build / cluster / analyze (build.cpp, cluster.cpp, analyze.cpp) ---------------------------

Graph build(const Extraction& extraction);

struct Communities {
	std::vector<std::vector<NodeIndex>> members;  // community id -> nodes (graphify's order)
	std::vector<double> cohesion;                 // per community
	std::vector<std::string> labels;              // "Community 0" until N4 names them
};
// graphify's cluster(): Louvain (networkx >= 3.7 arithmetic, seed 42), its splitting of oversized
// communities and its renumbering by size; writes Node::community
Communities cluster(Graph& graph);
std::vector<NodeIndex> louvain(const Graph& graph, double resolution = 1.0, uint64_t seed = 42);

struct GodNode { NodeIndex node; size_t degree; };
std::vector<GodNode> god_nodes(const Graph& graph, size_t top = 10);
struct Surprise {
	uint32_t edge; std::string why; double score;
	// graphify's surprise dict, as the report prints it
	std::string source, target;                 // labels, in the edge's true direction
	std::string source_file, target_file;
	std::string confidence, relation, note;
};
std::vector<Surprise> surprising_connections(const Graph& graph, const Communities& communities,
	size_t top = 5);
struct Question { std::string question, why; std::string type; bool low_confidence = false; };
std::vector<Question> suggest_questions(const Graph& graph, const Communities& communities,
	size_t top = 7);
std::vector<std::vector<NodeIndex>> find_import_cycles(const Graph& graph);
std::vector<double> betweenness(const Graph& graph, size_t samples = 0); // 0 = exact (small graphs)

// ---- report / export (report.cpp, export.cpp) --------------------------------------------------

struct ReportInput {
	const Graph* graph = nullptr;
	const Communities* communities = nullptr;
	const Corpus* corpus = nullptr;
	std::string scan_label;       // "worked/httpx/raw"
	std::string date;             // "2027-01-01"
};
std::string report(const ReportInput& input);                 // GRAPH_REPORT.md, graphify's layout
std::string to_json(const Graph& graph);                      // graph.json (node-link)
std::optional<Graph> from_json(std::string_view text);        // graph.json back (graphify's too)

// ---- query (query.cpp): graphify's serve.py tools, answered in text ---------------------------

struct QueryOptions {
	std::string mode = "bfs";     // "bfs" | "dfs"
	int depth = 3;
	size_t token_budget = 2000;
	std::vector<std::string> context_filters;
};
std::string query_graph(const Graph& graph, std::string_view question, const QueryOptions& = {});
std::string get_node(const Graph& graph, std::string_view label);
std::string get_neighbors(const Graph& graph, std::string_view label, std::string_view relation = {});
std::string get_community(const Graph& graph, int community);
std::string shortest_path(const Graph& graph, std::string_view from, std::string_view to,
	int max_hops = 8);
std::string god_nodes_text(const Graph& graph, size_t top = 10);
std::string graph_stats(const Graph& graph);
// Odin's G1 shorthands (terse "file:line name - why" lines), on top of the same index
std::string callers(const Graph& graph, std::string_view symbol, int depth = 1);
std::string callees(const Graph& graph, std::string_view symbol, int depth = 1);
std::string importers(const Graph& graph, std::string_view file);
std::string tests_of(const Graph& graph, std::string_view target);
std::string outline(const Graph& graph, std::string_view file);
std::vector<NodeIndex> find_nodes(const Graph& graph, std::string_view label); // best matches first

// ---- the whole pipeline (pipeline.cpp) ---------------------------------------------------------

struct Result {
	Graph graph;
	Communities communities;
	Corpus corpus;
	std::string report;           // GRAPH_REPORT.md
	double seconds = 0;
};
// detect -> extract -> build -> cluster -> report, on `root`
Result run(const std::filesystem::path& root, const DetectOptions& options = {}, unsigned threads = 0);
// writes graph.json and GRAPH_REPORT.md into `out_dir` (graphify-out/ for the CLI)
bool write_outputs(const Result& result, const std::filesystem::path& out_dir, std::string* error = nullptr);

} // namespace ed::graph
