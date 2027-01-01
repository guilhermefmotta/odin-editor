// graphify's build.py (build_from_json) on Odin's Graph: an undirected networkx Graph, one edge per
// node pair, edges added in (source, target, relation) order with graphify's collision rules,
// dangling endpoints resolved through normalize_id(), external import stubs, and the
// directory-qualified labels of same-named file nodes.
#include "graph/graph.hpp"
#include "graph/graph_internal.hpp"

#include <algorithm>
#include <cmath>
#include <unordered_set>

namespace ed::graph {

using namespace detail;

// ---- Graph ---------------------------------------------------------------------------------------

NodeIndex Graph::add_node(Node node) {
	auto it = by_id_.find(node.id);
	if (it != by_id_.end()) {
		// networkx: the attribute dict is updated; keep extras the new node does not carry
		Node& old = nodes_[it->second];
		auto extras = std::move(old.extra);
		for (auto& [k, v] : node.extra) set_extra(extras, k, v);
		int community = node.community >= 0 ? node.community : old.community;
		old = std::move(node);
		old.extra = std::move(extras);
		old.community = community;
		return it->second;
	}
	NodeIndex i = static_cast<NodeIndex>(nodes_.size());
	by_id_.emplace(node.id, i);
	nodes_.push_back(std::move(node));
	adj_.emplace_back();
	self_loop_.push_back(0);
	return i;
}

uint32_t Graph::edge_between(NodeIndex a, NodeIndex b) const {
	uint64_t key = (static_cast<uint64_t>(std::min(a, b)) << 32) | std::max(a, b);
	auto it = by_pair_.find(key);
	return it == by_pair_.end() ? kNoEdge : it->second;
}

NodeIndex Graph::find(std::string_view id) const {
	auto it = by_id_.find(std::string(id));
	return it == by_id_.end() ? kNoNode : it->second;
}

void Graph::add_edge(Edge edge) {
	NodeIndex a = find(edge.source), b = find(edge.target);
	if (a == kNoNode || b == kNoNode) return;
	uint64_t key = (static_cast<uint64_t>(std::min(a, b)) << 32) | std::max(a, b);
	auto it = by_pair_.find(key);
	if (it != by_pair_.end()) {
		Edge& old = edges_[it->second];
		auto extras = std::move(old.extra);
		for (auto& [k, v] : edge.extra) set_extra(extras, k, v);
		old = std::move(edge);
		old.extra = std::move(extras);
		return;
	}
	uint32_t e = static_cast<uint32_t>(edges_.size());
	by_pair_.emplace(key, e);
	edges_.push_back(std::move(edge));
	edge_ends_.emplace_back(a, b);
	adj_[a].emplace_back(b, e);
	if (a != b) adj_[b].emplace_back(a, e);
	else self_loop_[a] = 1;
}

// ---- build ---------------------------------------------------------------------------------------

namespace {

const char* lang_family(const std::string& ext) {
	struct F { const char* ext; const char* fam; };
	static const F k[] = {
		{ ".py", "py" }, { ".pyi", "py" }, { ".js", "js" }, { ".mjs", "js" }, { ".cjs", "js" }, { ".jsx", "js" },
		{ ".ts", "js" }, { ".tsx", "js" }, { ".mts", "js" }, { ".cts", "js" }, { ".go", "go" }, { ".rs", "rs" },
		{ ".java", "jvm" }, { ".kt", "jvm" }, { ".scala", "jvm" }, { ".groovy", "jvm" }, { ".c", "c" },
		{ ".h", "c" }, { ".cc", "c" }, { ".cpp", "c" }, { ".hpp", "c" }, { ".cxx", "c" }, { ".hh", "c" },
		{ ".hxx", "c" }, { ".cu", "c" }, { ".cuh", "c" }, { ".metal", "c" }, { ".m", "c" }, { ".mm", "c" },
		{ ".ino", "c" }, { ".rb", "rb" }, { ".rake", "rb" }, { ".php", "php" }, { ".cs", "cs" },
		{ ".swift", "swift" }, { ".lua", "lua" }, { ".vue", "js" }, { ".svelte", "js" }, { ".astro", "js" },
		{ ".ejs", "js" }, { ".kts", "jvm" }, { ".gradle", "jvm" }, { ".vb", "cs" }, { ".razor", "cs" },
		{ ".cshtml", "cs" }, { ".xaml", "cs" }, { ".phtml", "php" }, { ".php3", "php" }, { ".php4", "php" },
		{ ".php5", "php" }, { ".php7", "php" }, { ".phps", "php" }, { ".luau", "lua" }, { ".cbl", "cobol" },
		{ ".cob", "cobol" }, { ".cobol", "cobol" }, { ".cpy", "cobol" }, { ".liquid", "liquid" }, { ".r", "r" },
		{ ".sol", "solidity" }, { ".erl", "erlang" }, { ".hrl", "erlang" }, { ".escript", "erlang" },
		{ ".zig", "zig" }, { ".ex", "elixir" }, { ".exs", "elixir" }, { ".jl", "julia" }, { ".dart", "dart" },
		{ ".sql", "sql" }, { ".sh", "shell" }, { ".bash", "shell" }, { ".zsh", "shell" },
		{ ".ps1", "powershell" }, { ".psm1", "powershell" }, { ".psd1", "powershell" },
	};
	for (const F& f : k)
		if (ext == f.ext) return f.fam;
	return nullptr;
}

int confidence_rank(const std::string& c) {
	if (c == conf::Extracted) return 3;
	if (c == conf::Inferred) return 2;
	if (c == conf::Ambiguous) return 1;
	return 0;
}

bool is_generic(const std::string& r) { return r == "references" || r == rel::Uses || r == "mentions"; }
bool is_stub_relation(const std::string& r) { return r == rel::Imports || r == rel::ImportsFrom || r == "re_exports"; }
bool is_external_stub(const Node& n) {
	const std::string* ext = extra_of(n.extra, "external");
	return ext && *ext == "true" && extra_string(n.extra, "type") == "external" && n.source_file.empty();
}
bool origin_ast(const Edge& e) { const std::string* o = extra_of(e.extra, "_origin"); return o && *o == "\"ast\""; }

std::vector<std::string> path_parts(const std::string& sf) {
	std::vector<std::string> parts;
	std::string cur;
	for (char c : sf) {
		if (c == '/' || c == '\\') {
			if (!cur.empty()) parts.push_back(cur);
			cur.clear();
		} else cur += c;
	}
	if (!cur.empty()) parts.push_back(cur);
	return parts;
}

std::string join_tail(const std::vector<std::string>& parts, size_t k) {
	std::string out;
	for (size_t i = parts.size() - k; i < parts.size(); ++i) {
		if (!out.empty()) out += '/';
		out += parts[i];
	}
	return out;
}

// graphify's _disambiguate_file_node_labels (#2032)
void disambiguate_file_labels(Graph& g) {
	struct Member { NodeIndex n; std::string sf, label; };
	std::map<std::string, std::vector<Member>> groups; // basename -> members (dict order: first seen)
	std::vector<std::string> order;
	for (NodeIndex n = 0; n < g.node_count(); ++n) {
		const Node& d = g.node(n);
		if (d.source_file.empty() || d.label.empty() || !is_file_node_label(d.label, d.source_file)) continue;
		std::string sf = d.source_file;
		std::replace(sf.begin(), sf.end(), '\\', '/');
		std::string base = basename(sf);
		if (!groups.count(base)) order.push_back(base);
		groups[base].push_back({ n, d.source_file, d.label });
	}
	for (const auto& base : order) {
		auto& members = groups[base];
		std::vector<std::string> distinct;
		for (auto& m : members)
			if (std::find(distinct.begin(), distinct.end(), m.sf) == distinct.end()) distinct.push_back(m.sf);
		if (distinct.size() < 2) {
			for (auto& m : members)
				if (m.label != base) g.node(m.n).label = base;
			continue;
		}
		std::map<std::vector<std::string>, int> counts;
		std::map<std::string, std::vector<std::string>> parts_by_sf;
		for (auto& sf : distinct) {
			auto parts = path_parts(sf);
			parts_by_sf[sf] = parts;
			for (size_t k = 1; k <= parts.size(); ++k)
				counts[std::vector<std::string>(parts.end() - k, parts.end())]++;
		}
		std::map<std::string, std::string> label_by_sf;
		for (auto& [sf, parts] : parts_by_sf) {
			std::string resolved;
			bool found = false;
			for (size_t k = 1; k <= parts.size(); ++k) {
				if (counts[std::vector<std::string>(parts.end() - k, parts.end())] == 1) {
					resolved = join_tail(parts, k);
					found = true;
					break;
				}
			}
			label_by_sf[sf] = found ? resolved : join_tail(parts, parts.size());
		}
		for (auto& m : members) g.node(m.n).label = label_by_sf[m.sf];
	}
}

} // namespace

Graph build(const Extraction& extraction) {
	Graph g;
	for (const Node& in : extraction.nodes) {
		if (in.id.empty()) continue;
		Node n = in;
		if (n.file_type.empty()) n.file_type = "concept";
		static const char* k_types[] = { "code", "document", "paper", "image", "rationale", "concept" };
		bool known = false;
		for (const char* t : k_types) known = known || n.file_type == t;
		if (!known) {
			if (n.file_type == "markdown" || n.file_type == "text") n.file_type = "document";
			else if (n.file_type == "tool" || n.file_type == "library") n.file_type = "code";
			else n.file_type = "concept";
		}
		g.add_node(std::move(n));
	}

	// dangling endpoints: graphify's norm_to_id (the last node with a normalized id wins)
	std::unordered_set<std::string> stub_ids;
	std::unordered_map<std::string, std::string> stub_norm, norm_to_id;
	for (const Node& n : g.nodes())
		if (is_external_stub(n)) {
			stub_ids.insert(n.id);
			stub_norm[normalize_id(n.id)] = n.id;
		}
	for (const Node& n : g.nodes())
		if (!stub_ids.count(n.id) && n.id.rfind("ref:stylesheet:", 0) != 0) norm_to_id[normalize_id(n.id)] = n.id;
	auto resolve = [&](const std::string& raw) -> std::string {
		if (raw.rfind("ref:stylesheet:", 0) == 0) return raw;
		std::string norm = normalize_id(raw);
		auto it = norm_to_id.find(norm);
		if (it != norm_to_id.end()) return it->second;
		auto st = stub_norm.find(norm);
		return st != stub_norm.end() ? st->second : raw;
	};

	std::vector<const Edge*> edges;
	edges.reserve(extraction.edges.size());
	for (const Edge& e : extraction.edges) edges.push_back(&e);
	std::stable_sort(edges.begin(), edges.end(), [](const Edge* a, const Edge* b) {
		if (a->source != b->source) return a->source < b->source;
		if (a->target != b->target) return a->target < b->target;
		return a->relation < b->relation;
	});

	std::unordered_map<std::string, std::string> ext_cache;
	auto ext_of = [&](const std::string& sf) -> const std::string& {
		auto it = ext_cache.find(sf);
		if (it == ext_cache.end()) it = ext_cache.emplace(sf, suffix_lower(sf)).first;
		return it->second;
	};

	for (const Edge* pe : edges) {
		Edge e = *pe;
		if (e.source.empty() || e.target.empty()) continue;
		if (g.find(e.source) == kNoNode || stub_ids.count(e.source)) e.source = resolve(e.source);
		if (g.find(e.target) == kNoNode || stub_ids.count(e.target)) e.target = resolve(e.target);
		NodeIndex s = g.find(e.source), t = g.find(e.target);
		if (s == kNoNode || t == kNoNode) {
			if (is_stub_relation(e.relation) && s != kNoNode && t == kNoNode) {
				Node stub;
				stub.id = e.target;
				stub.label = e.target;
				stub.file_type = "concept";
				stub.extra = { { "type", "\"external\"" }, { "external", "true" } };
				t = g.add_node(std::move(stub));
			} else {
				continue;
			}
		}
		if (e.relation.empty()) continue;
		if (!(e.weight >= 0) || std::isinf(e.weight)) e.weight = 1.0;
		if (e.confidence_score < 0 || std::isinf(e.confidence_score)) e.confidence_score = 1.0; // NaN = absent, kept
		if (e.source_file.empty()) {
			e.source_file = g.node(s).source_file;
			if (e.source_file.empty()) e.source_file = g.node(t).source_file;
		}
		const std::string& r = e.relation;
		if (r == rel::Calls || r == rel::Imports || r == rel::ImportsFrom || r == "references") {
			const std::string& se = ext_of(g.node(s).source_file);
			const std::string& te = ext_of(g.node(t).source_file);
			const char* sf = lang_family(se);
			const char* tf = lang_family(te);
			if (r == rel::Calls) {
				std::string scf = se == ".vb" ? "vb" : (sf ? sf : "");
				std::string tcf = te == ".vb" ? "vb" : (tf ? tf : "");
				if (e.confidence == conf::Inferred && !se.empty() && !te.empty() && scf != tcf &&
					!extra_of(e.extra, "_vbnet_resolved"))
					continue;
			} else if (sf && tf && std::string(sf) != tf && std::string(sf) != "liquid") {
				continue;
			}
		}
		if (s == t && is_stub_relation(r)) continue;
		uint32_t existing = g.edge_between(s, t);
		if (existing != kNoEdge) {
			const Edge& old = g.edges()[existing];
			bool reverse = old.source == e.target && old.target == e.source;
			if (reverse && old.relation == r) {
				Edge upd = old;
				if ((r == rel::ImportsFrom || r == "re_exports") && !extra_of(e.extra, "type_only") &&
					!extra_of(e.extra, "deferred")) {
					set_extra(upd.extra, "reverse_import", "true");
					g.add_edge(std::move(upd));
				} else if (r == rel::Calls || r == rel::IndirectCall) {
					if (!extra_of(upd.extra, "reverse_call")) {
						std::string site = "{\"source_file\":";
						json_quote(site, e.source_file, false);
						site += ",\"source_location\":";
						json_quote(site, e.source_location, false);
						site += "}";
						set_extra(upd.extra, "reverse_call", site);
						g.add_edge(std::move(upd));
					}
				}
				continue;
			}
			if (reverse && (old.relation == rel::Method || old.relation == rel::Contains) &&
				(r == rel::Calls || r == rel::IndirectCall || r == "instantiates" || r == "uses_static_prop" ||
					r == "references_constant"))
				continue;
			if (is_generic(r) && !old.relation.empty() && !is_generic(old.relation)) continue;
			if (r == rel::Imports && old.relation == rel::Calls) continue;
			if (old.relation == r) {
				int er = confidence_rank(old.confidence), ir = confidence_rank(e.confidence);
				if (er > ir) continue;
				if (er == ir) {
					bool ea = origin_ast(old), ia = origin_ast(e);
					if (ea != ia) {
						if (ea) continue;
					} else if (!old.source_location.empty() && e.source_location.empty()) {
						continue;
					} else if (old.confidence_score > e.confidence_score) {
						continue;
					}
				}
			}
		}
		g.add_edge(std::move(e));
	}

	// isolated external stubs of the input go (graphify rebuilds them from their import edges)
	bool drop = false;
	for (const std::string& id : stub_ids) {
		NodeIndex n = g.find(id);
		if (n != kNoNode && g.degree(n) == 0) { drop = true; break; }
	}
	if (drop) {
		Graph pruned;
		for (NodeIndex n = 0; n < g.node_count(); ++n) {
			const Node& d = g.node(n);
			if (stub_ids.count(d.id) && g.degree(n) == 0) continue;
			pruned.add_node(d);
		}
		for (const Edge& e : g.edges()) pruned.add_edge(e);
		pruned.meta = g.meta;
		g = std::move(pruned);
	}
	disambiguate_file_labels(g);
	return g;
}

} // namespace ed::graph
