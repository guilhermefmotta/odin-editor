// graphify's analyze.py: god nodes, surprising connections, suggested questions (with networkx's
// betweenness centrality, sampled from random.Random(42) on graphs over 1000 nodes, as graphify
// does) and file-level import cycles.
#include "graph/graph.hpp"
#include "graph/graph_internal.hpp"

#include <algorithm>
#include <thread>
#include <cmath>
#include <map>
#include <numeric>
#include <set>

namespace ed::graph {

using namespace detail;

namespace {

bool noise_label(const std::string& label) {
	static const std::set<std::string> k = { "str", "int", "float", "bool", "bytes", "bytearray", "complex", "object",
		"True", "False", "MagicMock", "Mock", "AsyncMock", "NonCallableMock", "NonCallableMagicMock",
		"PropertyMock", "patch", "sentinel", "Path", "Any", "Optional", "List", "Dict", "Set", "Tuple", "Union",
		"Callable", "Type", "ClassVar", "Final", "Literal", "Protocol", "Counter", "defaultdict", "OrderedDict",
		"datetime", "Enum", "os", "sys", "re", "json", "io", "abc", "typing", "Foundation", "SwiftUI", "UIKit",
		"AppKit", "Combine", "String", "Int", "Double", "Float", "Bool", "Data", "URL", "Date", "UUID", "Sendable",
		"Codable", "Decodable", "Encodable", "Equatable", "Hashable", "Identifiable", "Comparable", "AnyObject",
		"Error", "LocalizedError", "NSObject", "NSString", "NSError", "NSLock", "View", "Color", "Font",
		"DispatchQueue" };
	return k.count(label) > 0;
}

const char* analyze_family(const std::string& ext) {
	struct F { const char* e; const char* f; };
	static const F k[] = { { ".py", "python" }, { ".pyw", "python" }, { ".js", "js" }, { ".jsx", "js" }, { ".mjs", "js" },
		{ ".cjs", "js" }, { ".ejs", "js" }, { ".ts", "js" }, { ".tsx", "js" }, { ".mts", "js" }, { ".cts", "js" },
		{ ".vue", "js" }, { ".svelte", "js" }, { ".go", "go" }, { ".rs", "rust" }, { ".java", "jvm" }, { ".kt", "jvm" },
		{ ".kts", "jvm" }, { ".scala", "jvm" }, { ".c", "c" }, { ".h", "c" }, { ".cpp", "c" }, { ".cc", "c" },
		{ ".cxx", "c" }, { ".hpp", "c" }, { ".ino", "c" }, { ".rb", "ruby" }, { ".rake", "ruby" },
		{ ".swift", "swift" }, { ".cs", "dotnet" }, { ".vb", "dotnet" }, { ".php", "php" }, { ".r", "r" },
		{ ".cbl", "cobol" }, { ".cob", "cobol" }, { ".cobol", "cobol" }, { ".cpy", "cobol" }, { ".liquid", "liquid" },
		{ ".sol", "solidity" }, { ".erl", "erlang" }, { ".hrl", "erlang" }, { ".escript", "erlang" } };
	for (const F& f : k)
		if (ext == f.e) return f.f;
	return nullptr;
}

bool cross_language(const std::string& a, const std::string& b) {
	const char* fa = analyze_family(suffix_lower(a));
	const char* fb = analyze_family(suffix_lower(b));
	if (!fa || !fb) return false;
	return std::string(fa) != fb;
}

// graphify's detect.py extension sets, for _file_category
std::string file_category(const std::string& path) {
	static const std::set<std::string> code = { ".py", ".pyw", ".pyi", ".ts", ".tsx", ".mts", ".cts", ".js", ".jsx",
		".mjs", ".cjs", ".ejs", ".vue", ".svelte", ".astro", ".go", ".rs", ".java", ".kt", ".kts", ".scala", ".groovy",
		".gradle", ".c", ".h", ".cpp", ".cc", ".cxx", ".hpp", ".hh", ".hxx", ".cu", ".cuh", ".m", ".mm", ".ino",
		".rb", ".rake", ".swift", ".cs", ".vb", ".razor", ".cshtml", ".php", ".lua", ".luau", ".r", ".sol", ".erl",
		".hrl", ".ex", ".exs", ".jl", ".dart", ".zig", ".sh", ".bash", ".zsh", ".ps1", ".psm1", ".sql", ".tf",
		".hcl", ".f90", ".f", ".pas", ".dfm", ".ml", ".lisp", ".v", ".sv", ".cbl", ".cob", ".cpy", ".liquid",
		".json", ".yaml", ".yml", ".toml", ".css", ".scss", ".html", ".xaml", ".sln", ".csproj", ".robot", ".dm" };
	static const std::set<std::string> paper = { ".pdf" };
	static const std::set<std::string> image = { ".png", ".jpg", ".jpeg", ".gif", ".webp", ".svg", ".bmp", ".tiff", ".ico" };
	size_t dot = path.rfind('.');
	std::string ext = dot == std::string::npos ? "" : py_lower(path.substr(dot));
	if (code.count(ext)) return "code";
	if (paper.count(ext)) return "paper";
	if (image.count(ext)) return "image";
	return "doc";
}

std::string top_level_dir(std::string path) {
	std::replace(path.begin(), path.end(), '\\', '/');
	while (path.rfind("./", 0) == 0) path.erase(0, 2);
	size_t s = path.find('/');
	return s == std::string::npos ? "." : path.substr(0, s);
}

const std::string& label_or_id(const Node& n) { return n.label.empty() ? n.id : n.label; }

// the edge's true ends (graphify's _src / _tgt)
std::pair<NodeIndex, NodeIndex> true_ends(const Graph& g, uint32_t e) {
	const Edge& d = g.edges()[e];
	NodeIndex s = g.find(d.source), t = g.find(d.target);
	if (s == kNoNode) s = g.edge_source(e);
	if (t == kNoNode) t = g.edge_target(e);
	return { s, t };
}

// networkx iterates G.edges() from the node first in order: (u, v) as it yields them
std::pair<NodeIndex, NodeIndex> nx_ends(const Graph& g, uint32_t e) {
	NodeIndex a = g.edge_source(e), b = g.edge_target(e);
	return a <= b ? std::make_pair(a, b) : std::make_pair(b, a);
}

std::vector<Surprise> cross_community(const Graph& g, const Communities& communities, size_t top) {
	std::vector<Surprise> out;
	if (top == 0) return out;
	if (communities.members.empty()) return out; // the betweenness fallback needs no communities; graphify passes them
	std::vector<int> cid(g.node_count(), -1);
	for (size_t c = 0; c < communities.members.size(); ++c)
		for (NodeIndex u : communities.members[c]) cid[u] = static_cast<int>(c);
	struct S { Surprise s; std::pair<int, int> pair; int order; };
	std::vector<S> all;
	for (uint32_t e : nx_edge_order(g)) {
		auto [u, v] = nx_ends(g, e);
		int cu = cid[u], cv = cid[v];
		if (cu < 0 || cv < 0 || cu == cv) continue;
		if (is_file_node(g, u) || is_file_node(g, v)) continue;
		const Edge& d = g.edges()[e];
		if (d.relation == rel::Imports || d.relation == rel::ImportsFrom || d.relation == rel::Contains ||
			d.relation == rel::Method)
			continue;
		auto [s, t] = true_ends(g, e);
		S item;
		item.s.edge = e;
		item.s.score = 0;
		item.s.source = label_or_id(g.node(s));
		item.s.target = label_or_id(g.node(t));
		item.s.source_file = g.node(s).source_file;
		item.s.target_file = g.node(t).source_file;
		item.s.confidence = d.confidence;
		item.s.relation = d.relation;
		item.s.note = "Bridges community " + std::to_string(cu) + " \xe2\x86\x92 community " + std::to_string(cv);
		item.pair = { std::min(cu, cv), std::max(cu, cv) };
		item.order = d.confidence == conf::Ambiguous ? 0 : d.confidence == conf::Inferred ? 1 : d.confidence == conf::Extracted ? 2 : 3;
		all.push_back(std::move(item));
	}
	std::stable_sort(all.begin(), all.end(), [](const S& a, const S& b) { return a.order < b.order; });
	std::set<std::pair<int, int>> seen;
	for (auto& s : all) {
		if (!seen.insert(s.pair).second) continue;
		out.push_back(std::move(s.s));
		if (out.size() >= top) break;
	}
	return out;
}

} // namespace

std::vector<GodNode> god_nodes(const Graph& g, size_t top) {
	std::vector<GodNode> out;
	if (top == 0) return out;
	std::vector<NodeIndex> order(g.node_count());
	std::iota(order.begin(), order.end(), 0);
	std::stable_sort(order.begin(), order.end(), [&](NodeIndex a, NodeIndex b) { return g.degree(a) > g.degree(b); });
	for (NodeIndex n : order) {
		if (is_file_node(g, n) || is_concept_node(g, n) || is_json_key_node(g, n)) continue;
		const std::string& ft = g.node(n).file_type;
		if (ft == "document" || ft == "paper" || ft == "image") continue;
		if (noise_label(g.node(n).label)) continue;
		out.push_back({ n, g.degree(n) });
		if (out.size() >= top) break;
	}
	return out;
}

std::vector<Surprise> surprising_connections(const Graph& g, const Communities& communities, size_t top) {
	if (top == 0) return {};
	std::set<std::string> sources;
	for (const Node& n : g.nodes())
		if (!n.source_file.empty()) {
			sources.insert(n.source_file);
			if (sources.size() > 1) break;
		}
	if (sources.size() <= 1) return cross_community(g, communities, top);

	std::vector<int> cid(g.node_count(), -1);
	for (size_t c = 0; c < communities.members.size(); ++c)
		for (NodeIndex u : communities.members[c]) cid[u] = static_cast<int>(c);
	std::vector<Surprise> cands;
	for (uint32_t e : nx_edge_order(g)) {
		auto [u, v] = nx_ends(g, e);
		const Edge& d = g.edges()[e];
		const std::string& relation = d.relation;
		if (relation == rel::Imports || relation == rel::ImportsFrom || relation == rel::Contains || relation == rel::Method)
			continue;
		if (is_concept_node(g, u) || is_concept_node(g, v)) continue;
		if (is_file_node(g, u) || is_file_node(g, v)) continue;
		const std::string& us = g.node(u).source_file;
		const std::string& vs = g.node(v).source_file;
		if (us.empty() || vs.empty() || us == vs) continue;
		// _surprise_score
		int score = 0;
		std::vector<std::string> reasons;
		const std::string& c = d.confidence;
		int bonus = c == conf::Ambiguous ? 3 : c == conf::Inferred ? 2 : 1;
		std::string cat_u = file_category(us), cat_v = file_category(vs);
		bool code_doc = (cat_u == "code" && cat_v == "doc") || (cat_u == "doc" && cat_v == "code");
		bool suppress = c == conf::Inferred && (relation == rel::Calls || relation == rel::Uses) &&
			(cross_language(us, vs) || code_doc);
		if (suppress) bonus = 0;
		score += bonus;
		if (c == conf::Ambiguous || c == conf::Inferred)
			reasons.push_back(py_lower(c) + " connection - not explicitly stated in source");
		if (cat_u != cat_v && !suppress) {
			score += 2;
			reasons.push_back("crosses file types (" + cat_u + " \xe2\x86\x94 " + cat_v + ")");
		}
		std::string repo_u = extra_string(g.node(u).extra, "repo"), repo_v = extra_string(g.node(v).extra, "repo");
		if ((repo_u != repo_v || top_level_dir(us) != top_level_dir(vs)) && !suppress) {
			score += 2;
			reasons.push_back("connects across different repos/directories");
		}
		if (cid[u] >= 0 && cid[v] >= 0 && cid[u] != cid[v] && !suppress) {
			score += 1;
			reasons.push_back("bridges separate communities");
		}
		if (relation == "semantically_similar_to") {
			score = static_cast<int>(score * 1.5);
			reasons.push_back("semantically similar concepts with no structural link");
		}
		size_t du = g.degree(u), dv = g.degree(v);
		if (std::min(du, dv) <= 2 && std::max(du, dv) >= 5) {
			score += 1;
			const std::string& peripheral = du <= 2 ? label_or_id(g.node(u)) : label_or_id(g.node(v));
			const std::string& hub = du <= 2 ? label_or_id(g.node(v)) : label_or_id(g.node(u));
			reasons.push_back("peripheral node `" + peripheral + "` unexpectedly reaches hub `" + hub + "`");
		}
		auto [s, t] = true_ends(g, e);
		Surprise sp;
		sp.edge = e;
		sp.score = score;
		sp.source = label_or_id(g.node(s));
		sp.target = label_or_id(g.node(t));
		sp.source_file = g.node(s).source_file;
		sp.target_file = g.node(t).source_file;
		sp.confidence = c;
		sp.relation = relation;
		std::string why;
		for (size_t i = 0; i < reasons.size(); ++i) why += (i ? "; " : "") + reasons[i];
		sp.why = why.empty() ? "cross-file semantic connection" : why;
		cands.push_back(std::move(sp));
	}
	std::stable_sort(cands.begin(), cands.end(), [](const Surprise& a, const Surprise& b) { return a.score > b.score; });
	if (cands.empty()) return cross_community(g, communities, top);
	if (cands.size() > top) cands.resize(top);
	return cands;
}

std::vector<double> betweenness(const Graph& g, size_t samples) {
	size_t n = g.node_count();
	std::vector<double> scores(n, 0.0);
	if (n == 0) return scores;
	size_t k = samples;
	if (k == n) k = 0;
	std::vector<size_t> sources;
	if (k == 0) {
		sources.resize(n);
		std::iota(sources.begin(), sources.end(), 0);
	} else {
		PyRandom rng(42);
		sources = rng.sample(n, k);
	}
	// adjacency as one flat array (CSR); the predecessors of w are its neighbours one level up,
	// found again on the way back instead of stored: the same sums in the same order as
	// networkx's P[w] lists (each v gets one term per w, and w runs in the same order)
	std::vector<uint32_t> start(n + 1, 0);
	for (NodeIndex v = 0; v < n; ++v) start[v + 1] = start[v] + static_cast<uint32_t>(g.adjacent(v).size());
	std::vector<NodeIndex> nb(start[n]);
	for (NodeIndex v = 0; v < n; ++v) {
		uint32_t at = start[v];
		for (const auto& [w, e] : g.adjacent(v)) nb[at++] = w;
	}
	// the sources in batches, one thread each; each source's delta is added to the scores in the
	// sources' order, so the floating-point sums are the sequential ones
	unsigned hw = std::max(1u, std::thread::hardware_concurrency());
	size_t batch = std::min<size_t>(sources.size(), std::min<size_t>(hw, 16));
	if (static_cast<double>(start[n]) * static_cast<double>(sources.size()) < 4e6) batch = 1; // small: threads cost more
	batch = std::max<size_t>(batch, 1);
	struct Work {
		std::vector<int32_t> dist;
		std::vector<double> sigma, delta;
		std::vector<NodeIndex> order;
	};
	std::vector<Work> work(std::max<size_t>(batch, 1));
	for (auto& w : work) {
		w.dist.assign(n, -1);
		w.sigma.assign(n, 0.0);
		w.delta.assign(n, 0.0);
	}
	auto one = [&](Work& wk, NodeIndex s) {
		auto& dist = wk.dist;
		auto& sigma = wk.sigma;
		auto& delta = wk.delta;
		auto& order = wk.order;
		dist[s] = 0;
		sigma[s] = 1.0;
		order.clear();
		order.push_back(s);
		for (size_t i = 0; i < order.size(); ++i) {
			NodeIndex v = order[i];
			int32_t next = dist[v] + 1;
			double sv = sigma[v];
			for (uint32_t k = start[v]; k < start[v + 1]; ++k) {
				NodeIndex w = nb[k];
				if (dist[w] < 0) {
					dist[w] = next;
					order.push_back(w);
				} else if (dist[w] != next) {
					continue;
				}
				sigma[w] += sv;
			}
		}
		for (size_t i = order.size(); i-- > 0;) {
			NodeIndex w = order[i];
			double coeff = (1 + delta[w]) / sigma[w];
			int32_t up = dist[w] - 1;
			for (uint32_t k = start[w]; k < start[w + 1]; ++k) {
				NodeIndex v = nb[k];
				if (dist[v] == up) delta[v] += sigma[v] * coeff;
			}
		}
	};
	auto reset = [&](Work& wk) {
		for (NodeIndex v : wk.order) {
			wk.dist[v] = -1;
			wk.sigma[v] = wk.delta[v] = 0.0;
		}
	};
	for (size_t at = 0; at < sources.size(); at += batch) {
		size_t count = std::min(batch, sources.size() - at);
		if (count == 1) one(work[0], static_cast<NodeIndex>(sources[at]));
		else {
			std::vector<std::thread> threads;
			for (size_t i = 0; i < count; ++i)
				threads.emplace_back([&, i] { one(work[i], static_cast<NodeIndex>(sources[at + i])); });
			for (auto& t : threads) t.join();
		}
		for (size_t i = 0; i < count; ++i) {
			Work& wk = work[i];
			NodeIndex s = static_cast<NodeIndex>(sources[at + i]);
			// networkx adds in the reverse BFS order of this source
			for (size_t j = wk.order.size(); j-- > 0;) {
				NodeIndex w = wk.order[j];
				if (w != s) scores[w] += wk.delta[w];
			}
			reset(wk);
		}
	}
	long long targets = static_cast<long long>(n) - 1;
	if (targets >= 2) {
		if (k == 0) {
			double scale = 1.0 / static_cast<double>(targets * (targets - 1));
			for (double& s : scores) s *= scale;
		} else {
			double kk = static_cast<double>(k);
			double source_scale = k > 1 ? 1.0 / static_cast<double>((static_cast<long long>(k) - 1) * (targets - 1)) : NAN;
			double other_scale = 1.0 / (kk * static_cast<double>(targets - 1));
			std::vector<char> sampled(n, 0);
			for (size_t s : sources) sampled[s] = 1;
			for (size_t i = 0; i < n; ++i) scores[i] *= sampled[i] ? source_scale : other_scale;
		}
	}
	return scores;
}

std::vector<Question> suggest_questions(const Graph& g, const Communities& communities, size_t top) {
	std::vector<Question> qs;
	std::vector<int> cid(g.node_count(), -1);
	for (size_t c = 0; c < communities.members.size(); ++c)
		for (NodeIndex u : communities.members[c]) cid[u] = static_cast<int>(c);
	auto clabel = [&](int c) {
		if (c >= 0 && static_cast<size_t>(c) < communities.labels.size()) return communities.labels[c];
		return "Community " + std::to_string(c);
	};
	for (uint32_t e : nx_edge_order(g)) {
		const Edge& d = g.edges()[e];
		if (d.confidence != conf::Ambiguous) continue;
		auto [u, v] = nx_ends(g, e);
		Question q;
		q.type = "ambiguous_edge";
		q.question = "What is the exact relationship between `" + label_or_id(g.node(u)) + "` and `" + label_or_id(g.node(v)) + "`?";
		q.why = "Edge tagged AMBIGUOUS (relation: " + (d.relation.empty() ? std::string("related to") : d.relation) + ") - confidence is low.";
		q.low_confidence = true;
		qs.push_back(std::move(q));
	}
	if (g.edge_count() > 0) {
		size_t n = g.node_count();
		size_t k = n > 1000 ? std::min<size_t>(100, n) : 0;
		std::vector<double> bc = betweenness(g, k);
		std::vector<NodeIndex> cand;
		for (NodeIndex u = 0; u < n; ++u)
			if (!is_file_node(g, u) && !is_concept_node(g, u) && bc[u] > 0) cand.push_back(u);
		std::stable_sort(cand.begin(), cand.end(), [&](NodeIndex a, NodeIndex b) { return bc[a] > bc[b]; });
		if (cand.size() > 3) cand.resize(3);
		for (NodeIndex u : cand) {
			int c = cid[u];
			std::string comm = c >= 0 ? clabel(c) : "unknown";
			std::set<int> others;
			for (const auto& [v, e] : g.adjacent(u))
				if (cid[v] >= 0 && cid[v] != c) others.insert(cid[v]);
			if (others.empty()) continue;
			std::string list;
			bool first = true;
			for (int o : others) {
				list += (first ? "`" : ", `") + clabel(o) + "`";
				first = false;
			}
			Question q;
			q.type = "bridge_node";
			q.question = "Why does `" + label_or_id(g.node(u)) + "` connect `" + comm + "` to " + list + "?";
			q.why = "High betweenness centrality (" + py_fixed(bc[u], 3) + ") - this node is a cross-community bridge.";
			qs.push_back(std::move(q));
		}
	}
	{
		std::vector<NodeIndex> nodes;
		for (NodeIndex u = 0; u < g.node_count(); ++u)
			if (!is_file_node(g, u)) nodes.push_back(u);
		std::stable_sort(nodes.begin(), nodes.end(), [&](NodeIndex a, NodeIndex b) { return g.degree(a) > g.degree(b); });
		if (nodes.size() > 5) nodes.resize(5);
		for (NodeIndex u : nodes) {
			// G.edges(node_id): the node's adjacency order, (node, neighbour)
			std::vector<std::pair<NodeIndex, uint32_t>> inferred;
			for (const auto& [v, e] : g.adjacent(u))
				if (g.edges()[e].confidence == conf::Inferred) inferred.emplace_back(v, e);
			if (inferred.size() < 2) continue;
			std::string others[2];
			for (int i = 0; i < 2; ++i) {
				auto [s, t] = true_ends(g, inferred[i].second);
				NodeIndex other = s == u ? t : s;
				others[i] = label_or_id(g.node(other));
			}
			const std::string& label = label_or_id(g.node(u));
			Question q;
			q.type = "verify_inferred";
			q.question = "Are the " + std::to_string(inferred.size()) + " inferred relationships involving `" + label +
				"` (e.g. with `" + others[0] + "` and `" + others[1] + "`) actually correct?";
			q.why = "`" + label + "` has " + std::to_string(inferred.size()) +
				" INFERRED edges - model-reasoned connections that need verification.";
			qs.push_back(std::move(q));
		}
	}
	{
		std::vector<NodeIndex> isolated;
		bool semantic = false;
		for (NodeIndex u = 0; u < g.node_count(); ++u) {
			const std::string& ft = g.node(u).file_type;
			if (ft == "document" || ft == "paper" || ft == "image") semantic = true;
			if (g.degree(u) <= 1 && !is_file_node(g, u) && !is_concept_node(g, u) &&
				!is_contains_only_ast_node(g, u) && ft != "rationale")
				isolated.push_back(u);
		}
		if (!isolated.empty()) {
			std::string labels;
			for (size_t i = 0; i < isolated.size() && i < 3; ++i)
				labels += (i ? ", `" : "`") + label_or_id(g.node(isolated[i])) + "`";
			Question q;
			q.type = "isolated_nodes";
			q.question = "What connects " + labels + " to the rest of the system?";
			q.why = std::to_string(isolated.size()) + " weakly-connected nodes found - " +
				(semantic ? "possible documentation gaps or missing edges" : "possible missing edges") + ".";
			qs.push_back(std::move(q));
		}
	}
	for (size_t c = 0; c < communities.members.size(); ++c) {
		double score = c < communities.cohesion.size() ? communities.cohesion[c] : 1.0;
		if (score < 0.15 && communities.members[c].size() >= 5) {
			Question q;
			q.type = "low_cohesion";
			q.question = "Should `" + clabel(static_cast<int>(c)) + "` be split into smaller, more focused modules?";
			q.why = "Cohesion score " + py_repr(score) + " - nodes in this community are weakly interconnected.";
			qs.push_back(std::move(q));
		}
	}
	if (qs.empty()) {
		Question q;
		q.type = "no_signal";
		q.why = "Not enough signal to generate questions. This usually means the corpus has no AMBIGUOUS edges, "
			"no bridge nodes, no INFERRED relationships, and all communities are tightly cohesive. Add more files "
			"or run with --mode deep to extract richer edges.";
		return { q };
	}
	// interleave the types (zip_longest over the types in first-seen order)
	std::vector<std::string> types;
	std::map<std::string, std::vector<Question>> by_type;
	for (auto& q : qs) {
		if (!by_type.count(q.type)) types.push_back(q.type);
		by_type[q.type].push_back(q);
	}
	std::vector<Question> out;
	for (size_t row = 0;; ++row) {
		bool any = false;
		for (const auto& t : types) {
			auto& list = by_type[t];
			if (row < list.size()) {
				out.push_back(list[row]);
				any = true;
			}
		}
		if (!any) break;
	}
	if (out.size() > top) out.resize(top);
	return out;
}

std::vector<std::vector<NodeIndex>> find_import_cycles(const Graph& g) {
	// file-level digraph of imports_from / re_exports (graphify returns file paths; the nodes here
	// are the file nodes of those paths, or the first node of the file when there is none)
	std::vector<std::string> files;
	std::map<std::string, int> fid;
	auto id_of = [&](const std::string& f) {
		auto it = fid.find(f);
		if (it != fid.end()) return it->second;
		int i = static_cast<int>(files.size());
		files.push_back(f);
		fid[f] = i;
		return i;
	};
	std::vector<std::vector<int>> out_adj;
	std::set<std::pair<int, int>> arcs;
	std::vector<std::pair<int, int>> arc_order;
	auto add_arc = [&](int a, int b) {
		if (arcs.insert({ a, b }).second) arc_order.emplace_back(a, b);
	};
	for (uint32_t e : nx_edge_order(g)) {
		const Edge& d = g.edges()[e];
		if (d.relation != rel::ImportsFrom && d.relation != "re_exports") continue;
		bool forward = !extra_of(d.extra, "deferred") && !extra_of(d.extra, "type_only");
		const std::string* rv = extra_of(d.extra, "reverse_import");
		bool reverse = rv && *rv == "true";
		if (!forward && !reverse) continue;
		const std::string& sf = d.source_file;
		if (sf.empty()) continue;
		auto [u, v] = nx_ends(g, e);
		const std::string& uf = g.node(u).source_file;
		const std::string& vf = g.node(v).source_file;
		std::string tf;
		if (uf == sf) tf = vf;
		else if (vf == sf) tf = uf;
		else tf = (!vf.empty() && vf != sf) ? vf : uf;
		if (tf.empty()) continue;
		int a = id_of(sf), b = id_of(tf);
		if (forward) add_arc(a, b);
		if (reverse) add_arc(b, a);
	}
	std::vector<std::vector<std::string>> cycles;
	// self-loops, then 2-cycles, then longer (length <= 5), at most 20
	for (size_t f = 0; f < files.size(); ++f)
		if (arcs.count({ static_cast<int>(f), static_cast<int>(f) })) cycles.push_back({ files[f] });
	for (auto [a, b] : arc_order)
		if (files[a] < files[b] && arcs.count({ b, a })) cycles.push_back({ files[a], files[b] });
	out_adj.assign(files.size(), {});
	for (auto [a, b] : arc_order)
		if (a != b) out_adj[a].push_back(b);
	std::set<std::vector<int>> seen;
	for (int len = 3; len <= 5 && cycles.size() < 20; ++len) {
		std::vector<std::vector<int>> found;
		for (int start = 0; start < static_cast<int>(files.size()); ++start) {
			// cycles whose smallest index is `start`
			std::vector<int> path = { start };
			std::function<void()> dfs = [&]() {
				int cur = path.back();
				for (int nx : out_adj[cur]) {
					if (nx == start && static_cast<int>(path.size()) == len) found.push_back(path);
					else if (nx > start && static_cast<int>(path.size()) < len &&
						std::find(path.begin(), path.end(), nx) == path.end()) {
						path.push_back(nx);
						dfs();
						path.pop_back();
					}
				}
			};
			dfs();
		}
		std::vector<std::vector<std::string>> named;
		for (auto& c : found) {
			std::vector<std::string> names;
			for (int i : c) names.push_back(files[i]);
			auto m = std::min_element(names.begin(), names.end());
			std::rotate(names.begin(), m, names.end());
			named.push_back(names);
		}
		std::sort(named.begin(), named.end());
		named.erase(std::unique(named.begin(), named.end()), named.end());
		for (auto& c : named) cycles.push_back(c);
	}
	if (cycles.size() > 20) cycles.resize(20);
	std::vector<std::vector<NodeIndex>> result;
	// map file paths to a node each (the file node when present)
	std::map<std::string, NodeIndex> file_node;
	for (NodeIndex u = 0; u < g.node_count(); ++u) {
		const Node& d = g.node(u);
		if (d.source_file.empty()) continue;
		if (is_file_node_label(d.label, d.source_file)) file_node[d.source_file] = u;
		else file_node.emplace(d.source_file, u);
	}
	for (auto& c : cycles) {
		// rotate to the smallest path first (graphify: cycle.index(min(cycle)))
		auto m = std::min_element(c.begin(), c.end());
		std::rotate(c.begin(), m, c.end());
		std::vector<NodeIndex> nodes;
		for (auto& f : c) nodes.push_back(file_node.count(f) ? file_node[f] : kNoNode);
		result.push_back(nodes);
	}
	return result;
}

} // namespace ed::graph
