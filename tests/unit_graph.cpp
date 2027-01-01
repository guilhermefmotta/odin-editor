// The code graph's pure parts (src/graph: build, cluster, analyze, report, export, query), the
// native port of graphify, against graphify 0.9.140 itself: tests/fixtures/graph/golden/<graph>/
// holds one of graphify's worked graphs (input.json) and what graphify answers for it, byte for
// byte: its clusters (clusters.txt), GRAPH_REPORT.md (dated 2027-01-01, 6 files, ~2,047 words),
// graph.json (to_json, graphify_version left out) and the serve.py tools' text (queries, nodes,
// neighbors, paths, communities, stats: one answer per input line, "\n=====\n" after each).
// Then Python's arithmetic (random, repr, round), build()'s networkx rules, the Odin shorthands,
// the pipeline on a fixture folder, and a speed check (200k nodes built and clustered).
#include "graph/graph.hpp"
#include "graph/graph_internal.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(condition)                                                                  \
	do {                                                                                  \
		++g_checks;                                                                       \
		if (!(condition)) {                                                               \
			++g_failures;                                                                 \
			std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #condition); \
		}                                                                                 \
	} while (0)

namespace fs = std::filesystem;
using namespace ed::graph;

const fs::path kFixtures = GRAPH_FIXTURES;

std::string read_file(const fs::path& path) {
	std::ifstream in(path, std::ios::binary);
	std::stringstream ss;
	ss << in.rdbuf();
	return ss.str();
}

std::vector<std::string> lines_of(const std::string& text) {
	std::vector<std::string> out;
	std::string line;
	std::istringstream in(text);
	while (std::getline(in, line))
		if (!line.empty()) out.push_back(line);
	return out;
}

// the first differing line, for a readable failure
void explain_diff(const char* what, const std::string& want, const std::string& got) {
	if (want == got) return;
	std::istringstream a(want), b(got);
	std::string la, lb;
	for (int n = 1;; ++n) {
		bool ea = !std::getline(a, la), eb = !std::getline(b, lb);
		if (ea && eb) break;
		if (ea || eb || la != lb) {
			std::fprintf(stderr, "  %s: line %d differs\n    want: %s\n    got:  %s\n", what, n, ea ? "<end>" : la.c_str(),
				eb ? "<end>" : lb.c_str());
			return;
		}
	}
}

bool same(const char* what, const std::string& want, const std::string& got) {
	explain_diff(what, want, got);
	return want == got;
}

// ---- graphify's worked graphs ---------------------------------------------------------------------

void test_golden(const std::string& name) {
	const fs::path dir = kFixtures / "golden" / name;
	std::string input = read_file(dir / "input.json");
	CHECK(!input.empty());
	if (input.empty()) return;

	// clusters (graphify's cluster(): Louvain, splits, renumbering)
	{
		auto g = from_json(input);
		CHECK(g.has_value());
		if (!g) return;
		Communities c = cluster(*g);
		std::string got;
		for (auto& members : c.members) {
			for (size_t i = 0; i < members.size(); ++i) got += (i ? " " : "") + g->node(members[i]).id;
			got += "\n";
		}
		CHECK(same((name + " clusters").c_str(), read_file(dir / "clusters.txt"), got));
	}
	// GRAPH_REPORT.md
	{
		auto g = from_json(input);
		Communities c = cluster(*g);
		Corpus corpus;
		corpus.total_files = 6;
		corpus.total_words = 2047;
		ReportInput in;
		in.graph = &*g;
		in.communities = &c;
		in.corpus = &corpus;
		in.scan_label = "corpus";
		in.date = "2027-01-01";
		CHECK(same((name + " report").c_str(), read_file(dir / "GRAPH_REPORT.md"), report(in)));
	}
	// graph.json, and read back to the same bytes
	std::string expected_json = read_file(dir / "graph.json");
	{
		auto g = from_json(input);
		for (auto& n : g->nodes()) n.community = -1;
		cluster(*g);
		std::string json = to_json(*g);
		CHECK(same((name + " graph.json").c_str(), expected_json, json));
		auto again = from_json(json);
		CHECK(again.has_value());
		if (again) CHECK(to_json(*again) == json);
	}
	// serve.py's tools on graphify's graph.json
	auto g = from_json(expected_json);
	CHECK(g.has_value());
	if (!g) return;
	auto answers = [&](const char* file, auto&& fn) {
		std::string got;
		for (auto& line : lines_of(read_file(dir / file))) got += fn(line) + "\n=====\n";
		return got;
	};
	CHECK(same((name + " query_graph").c_str(), read_file(dir / "queries.out"),
		answers("queries.txt", [&](const std::string& q) { return query_graph(*g, q); })));
	CHECK(same((name + " get_node").c_str(), read_file(dir / "nodes.out"),
		answers("nodes.txt", [&](const std::string& q) { return get_node(*g, q); })));
	CHECK(same((name + " get_neighbors").c_str(), read_file(dir / "neighbors.out"),
		answers("nodes.txt", [&](const std::string& q) { return get_neighbors(*g, q); })));
	CHECK(same((name + " shortest_path").c_str(), read_file(dir / "paths.out"), answers("paths.txt", [&](const std::string& q) {
		size_t bar = q.find('|');
		return shortest_path(*g, q.substr(0, bar), q.substr(bar + 1));
	})));
	std::string communities;
	for (int c : { 0, 1, 2, 99 }) communities += get_community(*g, c) + "\n=====\n";
	CHECK(same((name + " get_community").c_str(), read_file(dir / "communities.out"), communities));
	CHECK(same((name + " stats").c_str(), read_file(dir / "stats.out"),
		graph_stats(*g) + "\n=====\n" + god_nodes_text(*g) + "\n=====\n"));
}

// ---- Python's arithmetic ----------------------------------------------------------------------------

void test_python_arithmetic() {
	using namespace ed::graph::detail;
	PyRandom r(42);
	CHECK(r.getrandbits(32) == 2746317213u);
	CHECK(r.getrandbits(32) == 478163327u);
	CHECK(r.getrandbits(32) == 107420369u);
	PyRandom s(42);
	std::vector<int> x = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9 };
	s.shuffle(x);
	CHECK((x == std::vector<int>{ 7, 3, 2, 8, 5, 6, 9, 4, 0, 1 }));
	PyRandom t(42);
	CHECK((t.sample(100, 5) == std::vector<size_t>{ 81, 14, 3, 94, 35 }));
	CHECK(py_repr(0.1 + 0.2) == "0.30000000000000004");
	CHECK(py_repr(1e-05) == "1e-05");
	CHECK(py_repr(1e16) == "1e+16");
	CHECK(py_repr(123.0) == "123.0");
	CHECK(py_round_int(2.5) == 2);
	CHECK(py_round(0.125, 2) == 0.12);
	CHECK(py_thousands(1234567) == "1,234,567");
	CHECK(py_str_list({ "a", "b'c" }) == "['a', \"b'c\"]");
	CHECK(strip_diacritics("Caf\xc3\xa9 \xe2\x80\xa6") == "Cafe ...");
	CHECK(py_len("a\xc3\xa9\xe2\x80\xa6") == 3);
}

// ---- build(): networkx's rules ------------------------------------------------------------------------

Node node(std::string id, std::string label, std::string file, int line) {
	Node n;
	n.id = std::move(id);
	n.label = std::move(label);
	n.source_file = std::move(file);
	n.source_location = "L" + std::to_string(line);
	n.line = line;
	return n;
}

Edge edge(std::string s, std::string t, std::string relation, std::string file = "a.py", int line = 1,
	std::string confidence = conf::Extracted) {
	Edge e;
	e.source = std::move(s);
	e.target = std::move(t);
	e.relation = std::move(relation);
	e.source_file = std::move(file);
	e.source_location = "L" + std::to_string(line);
	e.confidence = std::move(confidence);
	e.confidence_score = e.confidence == conf::Extracted ? 1.0 : 0.8;
	return e;
}

// a small corpus: two files, a class with a method, calls across files and a test
Extraction small_corpus() {
	Extraction x;
	x.nodes = { node("a_py", "a.py", "a.py", 1), node("a_client", "Client", "a.py", 3), node("a_client_send", ".send()", "a.py", 5),
		node("a_helper", "helper()", "a.py", 20), node("b_py", "b.py", "b.py", 1), node("b_run", "run()", "b.py", 4),
		node("tests_test_a_py", "test_a.py", "tests/test_a.py", 1), node("tests_test_a_test_send", "test_send()", "tests/test_a.py", 3) };
	x.edges = { edge("a_py", "a_client", rel::Contains), edge("a_client", "a_client_send", rel::Method, "a.py", 5),
		edge("a_py", "a_helper", rel::Contains, "a.py", 20), edge("a_client_send", "a_helper", rel::Calls, "a.py", 6),
		edge("b_py", "b_run", rel::Contains, "b.py", 4), edge("b_py", "a_py", rel::ImportsFrom, "b.py", 1),
		edge("b_run", "a_client_send", rel::Calls, "b.py", 5, conf::Inferred),
		edge("tests_test_a_py", "tests_test_a_test_send", rel::Contains, "tests/test_a.py", 3),
		edge("tests_test_a_py", "a_py", rel::ImportsFrom, "tests/test_a.py", 1),
		edge("tests_test_a_test_send", "a_client_send", rel::Calls, "tests/test_a.py", 4, conf::Inferred),
		// the same pair twice: one edge, the later attributes (networkx's add_edge on nx.Graph)
		edge("a_client_send", "a_helper", rel::Calls, "a.py", 7),
		// a self-loop: degree counts it twice
		edge("a_helper", "a_helper", rel::Calls, "a.py", 21) };
	return x;
}

void test_build() {
	Graph g = build(small_corpus());
	CHECK(g.node_count() == 8);
	CHECK(g.edge_count() == 11);
	NodeIndex send = g.find("a_client_send"), helper = g.find("a_helper");
	CHECK(send != kNoNode && helper != kNoNode);
	uint32_t e = g.edge_between(send, helper);
	CHECK(e != kNoEdge);
	if (e != kNoEdge) CHECK(g.edges()[e].source_location == "L7");
	CHECK(g.edge_between(helper, send) == e);
	CHECK(g.degree(helper) == 4); // contains, calls, self-loop x2
	CHECK(g.find("nope") == kNoNode);

	// an input stub that only an import reaches stays, an unreached one goes
	Extraction x = small_corpus();
	x.edges.push_back(edge("b_py", "os", rel::Imports, "b.py", 2));
	Graph h = build(x);
	NodeIndex os = h.find("os");
	CHECK(os != kNoNode);
	if (os != kNoNode) CHECK(h.node(os).source_file.empty());

	// deterministic: the same input, the same graph.json
	Graph a = build(small_corpus()), b = build(small_corpus());
	cluster(a);
	cluster(b);
	CHECK(to_json(a) == to_json(b));
}

// ---- Odin's shorthands ---------------------------------------------------------------------------------

bool has_line(const std::string& text, const std::string& line) {
	for (auto& l : lines_of(text))
		if (l == line) return true;
	return false;
}

void test_shorthands() {
	Graph g = build(small_corpus());
	cluster(g);
	std::string c = callers(g, ".send()");
	CHECK(has_line(c, "b.py:4 run() - calls .send() (INFERRED 0.80)"));
	CHECK(has_line(c, "tests/test_a.py:3 test_send() - calls .send() (INFERRED 0.80)"));
	CHECK(has_line(callees(g, ".send()"), "a.py:20 helper() - called by .send()"));
	CHECK(has_line(callers(g, "helper", 2), "b.py:4 run() - calls .send() (INFERRED 0.80) [depth 2]"));
	CHECK(callers(g, "run") == "No callers of 'run' in the graph.");
	std::string o = outline(g, "a.py");
	CHECK(has_line(o, "a.py:3 Client - symbol"));
	CHECK(has_line(o, "a.py:5 .send() - method"));
	CHECK(has_line(o, "a.py:20 helper() - function"));
	std::string imp = importers(g, "a.py");
	CHECK(has_line(imp, "b.py:1 b.py - imports_from a.py"));
	CHECK(has_line(imp, "tests/test_a.py:1 test_a.py - imports_from a.py"));
	std::string t = tests_of(g, ".send()");
	CHECK(has_line(t, "tests/test_a.py:3 test_send() - calls .send()"));
	CHECK(!has_line(t, "b.py:4 run() - calls .send()"));
	CHECK(outline(g, "zzz.py") == "No file matching 'zzz.py' in the graph.");
	auto found = find_nodes(g, "send");
	CHECK(!found.empty());
	if (!found.empty()) CHECK(g.node(found[0]).id == "a_client_send");
	CHECK(get_node(g, ".send()").rfind("Node: .send()\n  ID: a_client_send\n  Source: a.py L5", 0) == 0);
	std::string path = shortest_path(g, "run()", "helper()");
	CHECK(path.rfind("Shortest path (2 hops):\n  run() --calls [INFERRED 0.80]--> .send() --calls [EXTRACTED]--> helper()", 0) == 0);
}

// ---- the pipeline on a folder ----------------------------------------------------------------------------

void test_pipeline() {
	const fs::path root = kFixtures / "python";
	if (!fs::exists(root)) return;
	Result r = run(root);
	CHECK(r.graph.node_count() > 0);
	CHECK(!r.communities.members.empty());
	CHECK(r.report.rfind("# Graph Report - ", 0) == 0);
	const fs::path out = fs::temp_directory_path() / "odin_graph_tests" / "graphify-out";
	std::error_code ec;
	fs::remove_all(out.parent_path(), ec);
	std::string error;
	CHECK(write_outputs(r, out, &error));
	CHECK(error.empty());
	auto back = from_json(read_file(out / "graph.json"));
	CHECK(back.has_value());
	if (back) CHECK(back->node_count() == r.graph.node_count() && back->edge_count() == r.graph.edge_count());
	CHECK(read_file(out / "GRAPH_REPORT.md") == r.report);
	fs::remove_all(out.parent_path(), ec);
}

// ---- speed: 200k nodes ------------------------------------------------------------------------------------

void test_speed() {
	// 2,000 files of 100 symbols: each symbol calls two in its file and one in another file
	const size_t files = 2000, per_file = 100;
	Extraction x;
	x.nodes.reserve(files * (per_file + 1));
	uint64_t state = 12345;
	auto next = [&] { state = state * 6364136223846793005ull + 1442695040888963407ull; return state >> 33; };
	for (size_t f = 0; f < files; ++f) {
		std::string file = "pkg" + std::to_string(f % 40) + "/mod" + std::to_string(f) + ".py";
		std::string fid = "pkg" + std::to_string(f % 40) + "_mod" + std::to_string(f);
		x.nodes.push_back(node(fid, "mod" + std::to_string(f) + ".py", file, 1));
		for (size_t s = 0; s < per_file; ++s) {
			std::string sid = fid + "_f" + std::to_string(s);
			x.nodes.push_back(node(sid, "f" + std::to_string(s) + "()", file, static_cast<int>(s * 10 + 2)));
			x.edges.push_back(edge(fid, sid, rel::Contains, file, static_cast<int>(s * 10 + 2)));
			for (int k = 0; k < 2; ++k)
				x.edges.push_back(edge(sid, fid + "_f" + std::to_string(next() % per_file), rel::Calls, file, static_cast<int>(s * 10 + 3)));
			size_t other = next() % files;
			x.edges.push_back(edge(sid, "pkg" + std::to_string(other % 40) + "_mod" + std::to_string(other) + "_f" + std::to_string(next() % per_file),
				rel::Calls, file, static_cast<int>(s * 10 + 4), conf::Inferred));
		}
	}
	// CPU time (std::clock): the same on an idle and on a loaded machine
	auto cpu = [] { return static_cast<double>(std::clock()) / CLOCKS_PER_SEC; };
	double t0 = cpu();
	Graph g = build(x);
	double t1 = cpu();
	Communities c = cluster(g);
	double t2 = cpu();
	std::string answer = query_graph(g, "mod17 f3");
	double t3 = cpu();
	Corpus corpus;
	ReportInput in;
	in.graph = &g;
	in.communities = &c;
	in.corpus = &corpus;
	in.scan_label = "speed";
	in.date = "2027-01-01";
	std::string md = report(in); // god nodes, surprises, sampled betweenness (k=100), communities
	double t4 = cpu();
	std::string json = to_json(g);
	double t5 = cpu();
	double build_s = t1 - t0, cluster_s = t2 - t1;
	std::fprintf(stderr, "  speed: %zu nodes, %zu edges: build %.2fs, cluster %.2fs (%zu communities), first query %.2fs, "
		"report %.2fs, to_json %.2fs (CPU)\n", g.node_count(), g.edge_count(), build_s, cluster_s, c.members.size(), t3 - t2,
		t4 - t3, t5 - t4);
	CHECK(md.rfind("# Graph Report - speed", 0) == 0);
	CHECK(json.size() > 1000);
	CHECK(g.node_count() == files * (per_file + 1));
	CHECK(!c.members.empty());
	CHECK(answer.rfind("Traversal: BFS", 0) == 0);
	CHECK(build_s + cluster_s < 10.0); // seconds of CPU
}

} // namespace

int main() {
	test_python_arithmetic();
	for (const char* name : { "httpx", "karpathy-repos", "mixed-corpus" }) test_golden(name);
	test_build();
	test_shorthands();
	test_pipeline();
	test_speed();
	std::printf("unit_graph: %d checks, %d failures\n", g_checks, g_failures);
	return g_failures ? 1 : 0;
}
