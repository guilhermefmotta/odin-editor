// graphify's cluster.py on Odin's Graph: community detection with networkx's Louvain (the path
// graphify takes without the optional graspologic/Leiden extra), reproduced step for step so the
// communities match graphify's for the same graph (networkx 3.4-3.6 arithmetic: its _one_level,
// _gen_graph and modularity, Python's random.Random(42) shuffle per level, threshold 1e-4,
// max_level 10), run on graphify's canonically ordered "stable" graph; then its splitting of
// oversized and low-cohesion communities, its size ordering, cohesion scores and hub labels.
#include "graph/graph.hpp"
#include "graph/graph_internal.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <unordered_map>

namespace ed::graph {

using namespace detail;

namespace {

// one level's weighted undirected graph, adjacency in networkx insertion order
struct WGraph {
	std::vector<std::vector<std::pair<int, double>>> adj; // (neighbour, weight), self-loop once
	std::unordered_map<uint64_t, std::pair<int, int>> where; // pair -> (slot in adj[min], slot in adj[max])
	explicit WGraph(size_t n) : adj(n) {}
	static uint64_t key(int a, int b) {
		int lo = std::min(a, b), hi = std::max(a, b);
		return (static_cast<uint64_t>(lo) << 32) | static_cast<uint32_t>(hi);
	}
	// networkx add_edge(u, v, weight=w): a new pair appends to both rows, an existing one updates
	void add_edge(int u, int v, double w) {
		auto it = where.find(key(u, v));
		if (it != where.end()) {
			int lo = std::min(u, v), hi = std::max(u, v);
			adj[lo][it->second.first].second = w;
			if (lo != hi) adj[hi][it->second.second].second = w;
			return;
		}
		int su = static_cast<int>(adj[u].size());
		adj[u].emplace_back(v, w);
		int sv = su;
		if (u != v) {
			sv = static_cast<int>(adj[v].size());
			adj[v].emplace_back(u, w);
		}
		int lo = std::min(u, v);
		where.emplace(key(u, v), lo == u ? std::make_pair(su, sv) : std::make_pair(sv, su));
	}
	double weight(int u, int v) const {
		auto it = where.find(key(u, v));
		if (it == where.end()) return 0;
		int lo = std::min(u, v);
		return adj[lo][it->second.first].second;
	}
	// networkx G.edges(data=True): from the first end in node order
	std::vector<std::tuple<int, int, double>> edges() const {
		std::vector<std::tuple<int, int, double>> out;
		std::vector<char> seen(adj.size(), 0);
		for (size_t n = 0; n < adj.size(); ++n) {
			for (const auto& [nb, w] : adj[n])
				if (!seen[nb]) out.emplace_back(static_cast<int>(n), nb, w);
			seen[n] = 1;
		}
		return out;
	}
	std::vector<double> degrees() const {
		std::vector<double> d(adj.size());
		for (size_t i = 0; i < adj.size(); ++i) {
			double s = 0;
			double self = 0;
			bool has_self = false;
			for (const auto& [nb, w] : adj[i]) {
				s += w;
				if (nb == static_cast<int>(i)) { self = w; has_self = true; }
			}
			d[i] = has_self ? s + self : s;
		}
		return d;
	}
};

// networkx modularity(G, communities) (communities as lists of level nodes, in order)
double modularity(const WGraph& g, const std::vector<std::vector<int>>& communities, double resolution) {
	std::vector<double> deg = g.degrees();
	double deg_sum = 0;
	for (double d : deg) deg_sum += d;
	double m = deg_sum / 2;
	double norm = 1 / (deg_sum * deg_sum);
	std::vector<int> member(g.adj.size(), -1);
	double total = 0;
	for (size_t c = 0; c < communities.size(); ++c) {
		int tag = static_cast<int>(c);
		for (int u : communities[c]) member[u] = tag;
		// weights are sums of 1.0 / 0.5 (dyadic): exact in any order
		double twice = 0, self = 0, ds = 0;
		for (int u : communities[c]) {
			for (const auto& [v, w] : g.adj[u]) {
				if (member[v] != tag) continue;
				if (v == u) self += w;
				else twice += w;
			}
			ds += deg[u];
		}
		double lc = twice / 2 + self;
		total = total + (lc / m - resolution * ds * ds * norm);
	}
	return total;
}

// networkx _one_level: node2com (level node -> community index, renumbered to the non-empty
// communities in order) and whether anything moved
struct Level { std::vector<int> com; int count = 0; bool improvement = false; };

Level one_level(const WGraph& g, double m, double resolution, PyRandom& rng) {
	int n = static_cast<int>(g.adj.size());
	std::vector<double> degrees = g.degrees();
	std::vector<double> stot = degrees;
	std::vector<std::vector<std::pair<int, double>>> nbrs(n);
	for (int i = 0; i < n; ++i)
		for (const auto& [v, w] : g.adj[i])
			if (v != i) nbrs[i].emplace_back(v, w);
	std::vector<int> node2com(n);
	std::iota(node2com.begin(), node2com.end(), 0);
	std::vector<int> size(n, 1);
	std::vector<int> rand_nodes(n);
	std::iota(rand_nodes.begin(), rand_nodes.end(), 0);
	rng.shuffle(rand_nodes);
	bool improvement = false;
	std::vector<double> acc(n, 0.0);
	std::vector<char> has(n, 0);
	std::vector<int> touched;
	double two_m2 = 2 * (m * m);
	int nb_moves = 1;
	while (nb_moves > 0) {
		nb_moves = 0;
		for (int u : rand_nodes) {
			double best_mod = 0;
			int best_com = node2com[u];
			touched.clear();
			for (const auto& [v, w] : nbrs[u]) {
				int c = node2com[v];
				if (!has[c]) { has[c] = 1; acc[c] = 0.0; touched.push_back(c); }
				acc[c] += w;
			}
			if (!has[best_com]) { has[best_com] = 1; acc[best_com] = 0.0; touched.push_back(best_com); }
			double degree = degrees[u];
			stot[best_com] -= degree;
			double remove_cost = -acc[best_com] / m + resolution * (stot[best_com] * degree) / two_m2;
			for (int c : touched) {
				double gain = remove_cost + acc[c] / m - resolution * (stot[c] * degree) / two_m2;
				if (gain > best_mod) {
					best_mod = gain;
					best_com = c;
				}
			}
			for (int c : touched) has[c] = 0;
			stot[best_com] += degree;
			if (best_com != node2com[u]) {
				size[node2com[u]]--;
				size[best_com]++;
				improvement = true;
				++nb_moves;
				node2com[u] = best_com;
			}
		}
	}
	Level level;
	std::vector<int> renum(n, -1);
	for (int c = 0; c < n; ++c)
		if (size[c] > 0) renum[c] = level.count++;
	level.com.resize(n);
	for (int i = 0; i < n; ++i) level.com[i] = renum[node2com[i]];
	level.improvement = improvement;
	return level;
}

// networkx louvain_communities(G, weight="weight", resolution, threshold=1e-4, max_level=10,
// seed=42) on `g` (the stable graph): community of each node, communities in networkx's order
std::vector<int> louvain_levels(const WGraph& stable, double resolution, uint64_t seed, double threshold,
	int max_level, int* count_out) {
	int n = static_cast<int>(stable.adj.size());
	std::vector<int> final_com(n);
	std::iota(final_com.begin(), final_com.end(), 0);
	*count_out = n;
	bool empty = true;
	for (const auto& row : stable.adj)
		if (!row.empty()) { empty = false; break; }
	if (empty) return final_com;

	PyRandom rng(seed);
	std::vector<std::vector<int>> singletons(n);
	for (int i = 0; i < n; ++i) singletons[i] = { i };
	double mod = modularity(stable, singletons, resolution);
	// graph = G.__class__(); add_weighted_edges_from(G.edges(data=weight))
	WGraph graph(n);
	for (auto [u, v, w] : stable.edges()) graph.add_edge(u, v, w);
	// graph.size(weight="weight"): the sum of the degrees (node order), halved
	double m = 0;
	for (double d : graph.degrees()) m += d;
	m /= 2;

	std::vector<int> orig(n); // original node -> current level node
	std::iota(orig.begin(), orig.end(), 0);
	Level level = one_level(graph, m, resolution, rng);
	int yielded = 0;
	while (true) {
		// yield
		for (int i = 0; i < n; ++i) orig[i] = level.com[orig[i]];
		final_com = orig;
		*count_out = level.count;
		++yielded;
		if (yielded >= max_level) break;
		std::vector<std::vector<int>> inner(level.count);
		for (int i = 0; i < static_cast<int>(level.com.size()); ++i) inner[level.com[i]].push_back(i);
		double new_mod = modularity(graph, inner, resolution);
		if (new_mod - mod <= threshold) break;
		mod = new_mod;
		WGraph next(level.count);
		for (auto [u, v, w] : graph.edges()) {
			int a = level.com[u], b = level.com[v];
			double temp = next.weight(a, b);
			next.add_edge(a, b, w + temp);
		}
		graph = std::move(next);
		level = one_level(graph, m, resolution, rng);
		if (!level.improvement) break;
	}
	return final_com;
}

double safe_weight(double w) { return (std::isfinite(w) && w >= 0) ? w : 1.0; }
double effective_weight(const Edge& e, double ambiguous_scale) {
	double w = safe_weight(e.weight);
	if (ambiguous_scale != 1.0 && e.confidence == conf::Ambiguous) w *= ambiguous_scale;
	return w;
}

// graphify's _partition (Louvain branch) on the subgraph induced by `nodes`: {node: community}
// as a list of communities in community-id order (members in the stable graph's order)
std::vector<std::vector<NodeIndex>> partition(const Graph& g, const std::vector<NodeIndex>& nodes,
	double resolution, double ambiguous_scale) {
	std::vector<NodeIndex> sorted = nodes;
	std::sort(sorted.begin(), sorted.end(), [&](NodeIndex a, NodeIndex b) { return g.node(a).id < g.node(b).id; });
	std::unordered_map<NodeIndex, int> pos;
	pos.reserve(sorted.size());
	for (size_t i = 0; i < sorted.size(); ++i) pos[sorted[i]] = static_cast<int>(i);
	struct Row { const std::string* a; const std::string* b; double w; int u, v; };
	std::vector<Row> rows;
	std::vector<char> done(g.node_count(), 0);
	for (NodeIndex u : nodes) {
		for (const auto& [v, e] : g.adjacent(u)) {
			if (!pos.count(v) || done[v]) continue;
			const Edge& ed = g.edges()[e];
			const std::string* sa = &g.node(u).id;
			const std::string* sb = &g.node(v).id;
			if (*sb < *sa) std::swap(sa, sb);
			rows.push_back({ sa, sb, effective_weight(ed, ambiguous_scale), pos[u], pos[v] });
		}
		done[u] = 1;
	}
	std::stable_sort(rows.begin(), rows.end(), [](const Row& x, const Row& y) {
		if (*x.a != *y.a) return *x.a < *y.a;
		if (*x.b != *y.b) return *x.b < *y.b;
		return x.w < y.w;
	});
	WGraph stable(sorted.size());
	for (const Row& r : rows) stable.add_edge(r.u, r.v, r.w);
	int count = 0;
	std::vector<int> com = louvain_levels(stable, resolution, 42, 1e-4, 10, &count);
	std::vector<std::vector<NodeIndex>> out(count);
	for (size_t i = 0; i < sorted.size(); ++i) out[com[i]].push_back(sorted[i]);
	return out;
}

double cohesion_of(const Graph& g, const std::vector<NodeIndex>& members, std::vector<int>& mark, int tag) {
	size_t n = members.size();
	if (n <= 1) return 1.0;
	for (NodeIndex u : members) mark[u] = tag;
	size_t endpoints = 0;
	for (NodeIndex u : members)
		for (const auto& [v, e] : g.adjacent(u))
			if (v != u && mark[v] == tag) ++endpoints;
	for (NodeIndex u : members) mark[u] = -1;
	double actual = static_cast<double>(endpoints / 2);
	double possible = static_cast<double>(n) * static_cast<double>(n - 1) / 2;
	return possible > 0 ? std::min(1.0, actual / possible) : 0.0;
}

std::vector<std::vector<NodeIndex>> split_community(const Graph& g, const std::vector<NodeIndex>& nodes,
	double ambiguous_scale) {
	auto by_id = [&](NodeIndex a, NodeIndex b) { return g.node(a).id < g.node(b).id; };
	std::vector<char> in(g.node_count(), 0);
	for (NodeIndex u : nodes) in[u] = 1;
	bool has_edges = false;
	for (NodeIndex u : nodes) {
		for (const auto& [v, e] : g.adjacent(u))
			if (in[v]) { has_edges = true; break; }
		if (has_edges) break;
	}
	if (!has_edges) {
		std::vector<NodeIndex> s = nodes;
		std::sort(s.begin(), s.end(), by_id);
		std::vector<std::vector<NodeIndex>> out;
		for (NodeIndex u : s) out.push_back({ u });
		return out;
	}
	auto sub = partition(g, nodes, 1.0, ambiguous_scale);
	if (sub.size() <= 1) {
		std::vector<NodeIndex> s = nodes;
		std::sort(s.begin(), s.end(), by_id);
		return { s };
	}
	for (auto& c : sub) std::sort(c.begin(), c.end(), by_id);
	return sub;
}

} // namespace

std::vector<NodeIndex> louvain(const Graph& graph, double resolution, uint64_t seed) {
	std::vector<NodeIndex> all(graph.node_count());
	std::iota(all.begin(), all.end(), 0);
	std::vector<NodeIndex> result(graph.node_count(), 0);
	std::sort(all.begin(), all.end(), [&](NodeIndex a, NodeIndex b) { return graph.node(a).id < graph.node(b).id; });
	WGraph stable(all.size());
	std::vector<int> pos(graph.node_count());
	for (size_t i = 0; i < all.size(); ++i) pos[all[i]] = static_cast<int>(i);
	struct Row { NodeIndex u, v; double w; };
	std::vector<Row> rows;
	for (uint32_t e = 0; e < graph.edge_count(); ++e)
		rows.push_back({ graph.edge_source(e), graph.edge_target(e), effective_weight(graph.edges()[e], 1.0) });
	std::stable_sort(rows.begin(), rows.end(), [&](const Row& x, const Row& y) {
		const std::string *xa = &graph.node(x.u).id, *xb = &graph.node(x.v).id;
		const std::string *ya = &graph.node(y.u).id, *yb = &graph.node(y.v).id;
		if (*xb < *xa) std::swap(xa, xb);
		if (*yb < *ya) std::swap(ya, yb);
		if (*xa != *ya) return *xa < *ya;
		if (*xb != *yb) return *xb < *yb;
		return x.w < y.w;
	});
	for (const Row& r : rows) stable.add_edge(pos[r.u], pos[r.v], r.w);
	int count = 0;
	std::vector<int> com = louvain_levels(stable, resolution, seed, 1e-4, 10, &count);
	for (size_t i = 0; i < all.size(); ++i) result[all[i]] = static_cast<NodeIndex>(com[i]);
	return result;
}

Communities cluster(Graph& graph) {
	Communities out;
	size_t n = graph.node_count();
	if (n == 0) return out;
	auto by_id = [&](NodeIndex a, NodeIndex b) { return graph.node(a).id < graph.node(b).id; };
	const double ambiguous_scale = [] {
		const char* env = std::getenv("GRAPHIFY_AMBIGUOUS_SCALE");
		if (env) {
			char* end = nullptr;
			double v = std::strtod(env, &end);
			if (end != env && std::isfinite(v) && v >= 0) return v;
		}
		return 0.5;
	}();

	std::vector<std::vector<NodeIndex>> final_communities;
	if (graph.edge_count() == 0) {
		std::vector<NodeIndex> all(n);
		std::iota(all.begin(), all.end(), 0);
		std::sort(all.begin(), all.end(), by_id);
		for (NodeIndex u : all) final_communities.push_back({ u });
	} else {
		std::vector<NodeIndex> isolates, connected;
		for (NodeIndex u = 0; u < n; ++u) (graph.degree(u) == 0 ? isolates : connected).push_back(u);
		std::vector<std::vector<NodeIndex>> raw;
		if (!connected.empty()) raw = partition(graph, connected, 1.0, ambiguous_scale);
		for (NodeIndex u : isolates) raw.push_back({ u });
		size_t max_size = std::max<size_t>(10, static_cast<size_t>(static_cast<double>(n) * 0.25));
		std::vector<std::vector<NodeIndex>> first;
		for (auto& nodes : raw) {
			if (nodes.size() > max_size) {
				for (auto& s : split_community(graph, nodes, ambiguous_scale)) first.push_back(std::move(s));
			} else {
				first.push_back(std::move(nodes));
			}
		}
		std::vector<int> mark(n, -1);
		for (auto& nodes : first) {
			if (nodes.size() >= 50 && cohesion_of(graph, nodes, mark, 0) < 0.05) {
				auto splits = split_community(graph, nodes, ambiguous_scale);
				if (splits.size() > 1) {
					for (auto& s : splits) final_communities.push_back(std::move(s));
					continue;
				}
			}
			final_communities.push_back(std::move(nodes));
		}
	}
	for (auto& c : final_communities) std::sort(c.begin(), c.end(), by_id);
	std::stable_sort(final_communities.begin(), final_communities.end(),
		[&](const std::vector<NodeIndex>& a, const std::vector<NodeIndex>& b) {
			if (a.size() != b.size()) return a.size() > b.size();
			return std::lexicographical_compare(a.begin(), a.end(), b.begin(), b.end(), by_id);
		});
	out.members = std::move(final_communities);

	// cohesion (score_all) and hub labels (label_communities_by_hub)
	std::vector<int> mark(n, -1);
	for (size_t c = 0; c < out.members.size(); ++c) {
		const auto& members = out.members[c];
		out.cohesion.push_back(cohesion_of(graph, members, mark, 0));
		NodeIndex hub = kNoNode;
		for (NodeIndex u : members) {
			if (hub == kNoNode || graph.degree(u) > graph.degree(hub) ||
				(graph.degree(u) == graph.degree(hub) && graph.node(u).id < graph.node(hub).id))
				hub = u;
		}
		std::string name;
		if (hub != kNoNode) {
			name = graph.node(hub).label.empty() ? graph.node(hub).id : graph.node(hub).label;
			size_t a = name.find_first_not_of(" \t\r\n\f\v"), b = name.find_last_not_of(" \t\r\n\f\v");
			name = a == std::string::npos ? "" : name.substr(a, b - a + 1);
			if (name.size() >= 2 && name.compare(name.size() - 2, 2, "()") == 0) name.resize(name.size() - 2);
		}
		if (name.empty()) name = "Community " + std::to_string(c);
		out.labels.push_back(name);
		for (NodeIndex u : members) {
			graph.node(u).community = static_cast<int>(c);
			std::string q;
			json_quote(q, name, false);
			set_extra(graph.node(u).extra, "community_name", q);
		}
	}
	return out;
}

} // namespace ed::graph
