// graphify's serve.py query tools on Odin's Graph: query_graph (term scoring with IDF, seeds, a
// BFS / DFS around them, the subgraph as NODE / EDGE lines under a token budget), get_node,
// get_neighbors, get_community, shortest_path, god_nodes, graph_stats, with graphify's text; and
// Odin's terse shorthands (callers, callees, importers, tests_of, outline) on the same index.
#include "graph/graph.hpp"
#include "graph/graph_internal.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace ed::graph {

using namespace detail;

namespace {

// ---- text helpers ---------------------------------------------------------------------------------

bool word_byte(unsigned char c) { return c >= 0x80 || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }

// re.findall(r"[^\W_]+", s) on an already lowered string
std::vector<std::string> tokens_of(std::string_view s, bool keep_underscore) {
	std::vector<std::string> out;
	std::string cur;
	for (unsigned char c : s) {
		bool w = word_byte(c) && (keep_underscore || c != '_');
		if (w) cur += static_cast<char>(c);
		else if (!cur.empty()) { out.push_back(cur); cur.clear(); }
	}
	if (!cur.empty()) out.push_back(cur);
	return out;
}

std::vector<std::string> search_tokens(std::string_view text) { return tokens_of(py_lower(strip_diacritics(text)), false); }

std::string join(const std::vector<std::string>& v, const char* sep) {
	std::string out;
	for (size_t i = 0; i < v.size(); ++i) {
		if (i) out += sep;
		out += v[i];
	}
	return out;
}

bool starts_with(std::string_view s, std::string_view p) { return s.size() >= p.size() && s.compare(0, p.size(), p) == 0; }
bool ends_with(std::string_view s, std::string_view p) { return s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0; }
bool contains(std::string_view s, std::string_view p) { return s.find(p) != std::string_view::npos; }

std::string sanitize(std::string_view text) {
	std::string out;
	for (unsigned char c : text)
		if (c >= 0x20 && c != 0x7f) out += static_cast<char>(c);
	// cap at 256 code points
	size_t n = 0;
	for (size_t i = 0; i < out.size(); ++i)
		if ((static_cast<unsigned char>(out[i]) & 0xc0) != 0x80 && ++n > 256) { out.resize(i); break; }
	return out;
}

// byte offset of the n-th code point (Python slicing s[:n])
size_t cp_offset(std::string_view s, size_t n) {
	size_t count = 0;
	for (size_t i = 0; i < s.size(); ++i) {
		if ((static_cast<unsigned char>(s[i]) & 0xc0) != 0x80) {
			if (count == n) return i;
			++count;
		}
	}
	return s.size();
}
size_t count_of(std::string_view s, std::string_view needle) {
	size_t n = 0;
	for (size_t p = s.find(needle); p != std::string_view::npos; p = s.find(needle, p + 1)) ++n;
	return n;
}

bool has_chinese(std::string_view s) {
	for (size_t i = 0; i + 2 < s.size(); ++i) {
		unsigned char c = static_cast<unsigned char>(s[i]);
		if (c >= 0xe4 && c <= 0xe9) return true;
	}
	return false;
}

bool searchable(const std::string& t) {
	for (char c : t)
		if (!(c >= 'a' && c <= 'z')) return true;
	return t.size() > 2;
}

const std::set<std::string>& stopwords() {
	static const std::set<std::string> k = { "how", "what", "why", "when", "where", "which", "who", "whom", "whose",
		"does", "did", "is", "are", "was", "were", "be", "been", "being", "can", "could", "should", "would", "will",
		"shall", "may", "might", "must", "has", "have", "had", "the", "and", "but", "not", "for", "from", "with",
		"without", "into", "onto", "off", "that", "this", "these", "those", "there", "here", "its", "their", "them",
		"they", "about", "any", "all", "some", "work", "works", "working", "get", "gets", "got", "getting", "der",
		"die", "das", "den", "dem", "ein", "eine", "und", "oder", "nicht", "wie", "wer", "wann", "wo", "warum",
		"wieso", "welche", "welcher", "welches", "ist", "sind", "wird", "wurde", "hat", "haben", "kann", "koennen",
		"k\xc3\xb6nnen", "soll", "muss", "sich", "bei", "mit", "von", "fuer", "f\xc3\xbcr", "ueber", "\xc3\xbc" "ber",
		"nach", "aus", "gibt", "es", "funktioniert", "geaendert", "ge\xc3\xa4ndert", "aendert", "\xc3\xa4ndert",
		"pourquoi", "quand", "quel", "quelle", "quels", "quelles", "quoi", "qui", "que", "est", "sont", "fonctionne",
		"cette", "dans", "avec", "o\xc3\xb9", "c\xc3\xb3mo", "como", "qu\xc3\xa9", "cu\xc3\xa1l", "cu\xc3\xa1les",
		"cu\xc3\xa1ndo", "d\xc3\xb3nde", "donde", "porque", "por", "para", "funciona", "est\xc3\xa1", "est\xc3\xa1n",
		"hay", "qual", "quais", "quando", "onde", "s\xc3\xa3o", "est\xc3\xa3o", "tem", "uma", "n\xc3\xa3o",
		"perch\xc3\xa9", "cosa", "quale", "quali", "dove", "funziona", "sono", "che", "della" };
	return k;
}

const std::set<std::string>& relational_terms() {
	static const std::set<std::string> k = { "call", "calls", "called", "caller", "callers", "invoke", "invokes",
		"invoked", "use", "uses", "used", "using", "import", "imports", "imported", "export", "exports", "exported",
		"extend", "extends", "extended", "implement", "implements", "implemented", "depend", "depends", "reference",
		"references", "referenced" };
	return k;
}

// graphify's _query_terms
std::vector<std::string> query_terms(std::string_view question) {
	std::vector<std::string> terms;
	std::string raw;
	auto flush = [&] {
		if (raw.empty()) return;
		std::string low = py_lower(raw);
		if (has_chinese(raw)) {
			// no jieba: bigrams plus the whole term
			std::vector<std::string> cps;
			for (size_t i = 0; i < low.size();) {
				size_t len = 1;
				unsigned char c = static_cast<unsigned char>(low[i]);
				if (c >= 0xf0) len = 4; else if (c >= 0xe0) len = 3; else if (c >= 0xc0) len = 2;
				cps.push_back(low.substr(i, len));
				i += len;
			}
			std::vector<std::string> segs;
			for (size_t i = 0; i + 1 < cps.size(); ++i) segs.push_back(cps[i] + cps[i + 1]);
			if (segs.empty()) segs.push_back(low);
			if (cps.size() > 1 && std::find(segs.begin(), segs.end(), low) == segs.end()) segs.push_back(low);
			for (auto& s : segs)
				if (!s.empty() && searchable(s)) terms.push_back(s);
		} else {
			for (auto& t : tokens_of(low, true))
				if (searchable(t)) terms.push_back(t);
		}
		raw.clear();
	};
	for (char c : question) {
		if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v') flush();
		else raw += c;
	}
	flush();
	std::vector<std::string> content;
	for (auto& t : terms)
		if (!stopwords().count(t)) content.push_back(t);
	return content.empty() ? terms : content;
}

// ---- per-graph index (graphify caches these on G.graph) ------------------------------------------

struct Fields {
	std::string norm_label, bare_label, label_tokens, source, source_tokens, nid_lower, nid_norm, rationale;
	size_t label_len = 0;
	bool test_like = false, doc_like = false; // _query_path_weight's path classes
	size_t qual_tokens = 0; // graphify's _qualified_tail: qualifier tokens (0 = none) and the tail key
	std::string qual_tail;
};

std::optional<std::pair<size_t, std::string>> qualified_tail(std::string_view label);
bool is_test_path(const std::string& path);
void path_class(const Node& d, bool& test_like, bool& doc_like);

struct Index {
	const Graph* graph = nullptr;
	size_t nodes = 0, edges = 0;
	std::vector<Fields> fields;
	std::vector<size_t> degree;
	size_t hub_threshold = 50;
	// graphify's _traversal_view: the undirected graph rebuilt from the directed arcs in
	// DiGraph.edges() order (each node's outgoing arcs), which sets every node's neighbour order
	std::vector<std::vector<std::pair<NodeIndex, uint32_t>>> trav;
	std::unordered_map<std::string, double> idf;
};

std::mutex g_index_mutex;

std::shared_ptr<Index> index_of(const Graph& g) {
	static std::unordered_map<const Graph*, std::shared_ptr<Index>> cache;
	std::lock_guard<std::mutex> lock(g_index_mutex);
	auto& slot = cache[&g];
	if (slot && slot->nodes == g.node_count() && slot->edges == g.edge_count()) return slot;
	if (cache.size() > 16) { // a few graphs at a time; old ones go
		cache.clear();
	}
	auto idx = std::make_shared<Index>();
	idx->graph = &g;
	idx->nodes = g.node_count();
	idx->edges = g.edge_count();
	idx->fields.resize(g.node_count());
	idx->degree.resize(g.node_count());
	std::vector<size_t> degs;
	for (NodeIndex n = 0; n < g.node_count(); ++n) {
		const Node& d = g.node(n);
		Fields& f = idx->fields[n];
		f.norm_label = py_lower(strip_diacritics(d.label));
		f.bare_label = f.norm_label;
		while (!f.bare_label.empty() && (f.bare_label.back() == '(' || f.bare_label.back() == ')')) f.bare_label.pop_back();
		f.label_tokens = join(search_tokens(d.label), " ");
		f.source = py_lower(d.source_file);
		f.source_tokens = join(search_tokens(d.source_file), " ");
		f.nid_lower = py_lower(d.id);
		f.nid_norm = py_lower(strip_diacritics(d.id));
		std::string rationale = extra_string(d.extra, "rationale");
		if (!rationale.empty()) f.rationale = py_lower(strip_diacritics(rationale));
		f.label_len = py_len(d.label.empty() ? d.id : d.label);
		path_class(d, f.test_like, f.doc_like);
		if (auto q = qualified_tail(f.norm_label)) { f.qual_tokens = q->first; f.qual_tail = q->second; }
		idx->degree[n] = g.degree(n);
		degs.push_back(g.degree(n));
	}
	idx->trav.assign(g.node_count(), {});
	for (NodeIndex u = 0; u < g.node_count(); ++u)
		for (const auto& [w, e] : g.adjacent(u)) {
			if (g.find(g.edges()[e].source) != u) continue;
			idx->trav[u].emplace_back(w, e);
			if (w != u) idx->trav[w].emplace_back(u, e);
		}
	if (!degs.empty()) {
		std::sort(degs.begin(), degs.end());
		idx->hub_threshold = std::max<size_t>(50, degs[static_cast<size_t>(static_cast<double>(degs.size()) * 0.99)]);
	}
	cache[&g] = idx;
	return idx;
}

double idf_of(Index& idx, const std::string& t) {
	{
		std::lock_guard<std::mutex> lock(g_index_mutex);
		auto it = idx.idf.find(t);
		if (it != idx.idf.end()) return it->second;
	}
	size_t df = 0;
	for (const Fields& f : idx.fields)
		if (contains(f.norm_label, t)) ++df;
	double n = static_cast<double>(idx.nodes ? idx.nodes : 1);
	double v = std::log(1 + n / (1 + static_cast<double>(df)));
	std::lock_guard<std::mutex> lock(g_index_mutex);
	idx.idf[t] = v;
	return v;
}

// ---- scoring (graphify's _score_query) -------------------------------------------------------------

bool is_name_segment(const std::string& seg) {
	static const std::set<std::string> suffixes = { "py", "pyi", "js", "jsx", "ts", "tsx", "mjs", "cjs", "go", "rs",
		"java", "kt", "kts", "c", "h", "cc", "cpp", "hpp", "cs", "rb", "php", "swift", "scala", "lua", "sh", "bash",
		"sql", "md", "rst", "txt", "yml", "yaml", "toml", "json", "ini", "cfg", "htm", "html", "css", "scss", "vue",
		"svelte", "ex", "exs", "erl", "hs", "ml", "clj", "dart", "proto", "graphql" };
	if (seg.empty()) return false;
	bool digits = std::all_of(seg.begin(), seg.end(), [](char c) { return c >= '0' && c <= '9'; });
	return !digits && !suffixes.count(seg);
}

std::string name_key(std::string_view text) {
	std::string s(text);
	const std::string edges = "()[]{} ";
	size_t a = s.find_first_not_of(edges), b = s.find_last_not_of(edges);
	s = a == std::string::npos ? "" : s.substr(a, b - a + 1);
	return join(tokens_of(py_lower(s), false), " ");
}

// graphify's _qualified_tail on a lowered label: (qualifier tokens, tail key), or none
std::optional<std::pair<size_t, std::string>> qualified_tail(std::string_view label) {
	std::string l(label);
	size_t a = l.find_first_not_of(" \t\r\n"), b = l.find_last_not_of(" \t\r\n");
	l = a == std::string::npos ? "" : l.substr(a, b - a + 1);
	bool maybe = false;
	for (size_t i = 0; i < l.size(); ++i) {
		char c = l[i];
		if (c == '.' || c == ':' || c == '/' || c == '\\' || c == '@') { maybe = true; break; }
		if (i + 1 < l.size() && ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) && l[i + 1] >= 'A' && l[i + 1] <= 'Z') { maybe = true; break; }
	}
	if (!maybe) return std::nullopt;
	std::vector<std::string> parts;
	std::string cur;
	for (size_t i = 0; i < l.size(); ++i) {
		char c = l[i];
		if (c == '.' || c == '/' || c == '\\' || c == ':' || c == '@') {
			if (!cur.empty()) parts.push_back(cur);
			cur.clear();
		} else cur += c;
	}
	if (!cur.empty()) parts.push_back(cur);
	while (!parts.empty() && !is_name_segment(parts.back())) parts.pop_back();
	if (parts.empty()) return std::nullopt;
	if (parts.size() > 1) {
		std::vector<std::string> head(parts.begin(), parts.end() - 1);
		size_t ht = search_tokens(join(head, " ")).size();
		if (ht) return std::make_pair(ht, name_key(parts.back()));
	}
	return std::nullopt; // the CamelCase fallback never fires on a lowered label
}

bool is_test_path(const std::string& path) {
	if (path.empty()) return false;
	std::string norm = path;
	std::replace(norm.begin(), norm.end(), '\\', '/');
	std::vector<std::string> segs;
	std::string cur;
	for (char c : norm) {
		if (c == '/') { if (!cur.empty()) segs.push_back(cur); cur.clear(); }
		else cur += c;
	}
	if (!cur.empty()) segs.push_back(cur);
	static const std::set<std::string> dirs = { "tests", "test", "spec", "specs", "__tests__" };
	for (auto& s : segs)
		if (dirs.count(py_lower(s))) return true;
	if (segs.empty()) return false;
	std::string name = segs.back(), low = py_lower(name);
	if (starts_with(low, "test_")) return true;
	size_t dot = low.rfind('.');
	auto before_ext = [&](std::string_view suffix) {
		// .*<suffix>\..+$
		for (size_t p = low.find(suffix); p != std::string::npos; p = low.find(suffix, p + 1)) {
			size_t after = p + suffix.size();
			if (after < low.size() && low[after] == '.' && after + 1 < low.size()) return true;
		}
		return false;
	};
	if (before_ext("_test") || before_ext(".test") || before_ext(".spec") || before_ext("_spec")) return true;
	if (ends_with(low, ".tests.ps1")) return true;
	// Java / C# FooTest.java / FooTests.cs
	if (dot != std::string::npos) {
		std::string stem = name.substr(0, dot);
		if ((ends_with(stem, "Test") && stem.size() > 4) || (ends_with(stem, "Tests") && stem.size() > 5)) return true;
	}
	return false;
}

void path_class(const Node& d, bool& test_like, bool& doc_like) {
	std::string path = d.source_file;
	std::replace(path.begin(), path.end(), '\\', '/');
	std::string low = py_lower(path);
	std::vector<std::string> parts;
	{
		std::string cur;
		for (char c : low) {
			if (c == '/') { parts.push_back(cur); cur.clear(); }
			else cur += c;
		}
		parts.push_back(cur);
	}
	test_like = is_test_path(path) || parts.back() == "conftest.py" ||
		std::find(parts.begin(), parts.end() - 1, "testing") != parts.end() - 1;
	static const char* k_doc_suffix[] = { ".md", ".rst", ".txt", ".yml", ".yaml", ".toml", ".cfg", ".ini", ".json" };
	doc_like = path.empty() || d.file_type == "document" || d.file_type == "paper" || d.file_type == "image";
	for (const char* s : k_doc_suffix) doc_like = doc_like || ends_with(parts.back(), s);
	for (size_t i = 0; i + 1 < parts.size(); ++i)
		doc_like = doc_like || parts[i] == "doc" || parts[i] == "docs" || parts[i] == "example" || parts[i] == "examples";
}

struct Scored { double score; NodeIndex node; };

struct QueryScores {
	std::vector<Scored> ranked;
	std::vector<std::pair<std::string, NodeIndex>> best_by_term; // term -> seed
	std::vector<std::string> term_order;
};

QueryScores score_query(const Graph& g, Index& idx, const std::vector<std::string>& terms, bool per_term,
	bool path_weight, bool demote_docs = true) {
	QueryScores qs;
	std::vector<std::string> raw_terms;
	for (auto& t : terms)
		for (auto& tok : search_tokens(t)) raw_terms.push_back(tok);
	std::vector<std::string> norm_terms;
	for (auto& t : raw_terms)
		if (std::find(norm_terms.begin(), norm_terms.end(), t) == norm_terms.end()) norm_terms.push_back(t);
	size_t n_terms = norm_terms.size();
	std::unordered_map<std::string, double> idf;
	for (auto& t : norm_terms) idf[t] = idf_of(idx, t);
	auto w_of = [&](const std::string& t) { auto it = idf.find(t); return it == idf.end() ? 1.0 : it->second; };
	std::string joined = join(norm_terms, " ");
	double joined_w = 1.0;
	if (!norm_terms.empty()) {
		joined_w = w_of(norm_terms[0]);
		for (auto& t : norm_terms) joined_w = std::max(joined_w, w_of(t));
	}
	struct Pair { std::string spaced, flat; double w; };
	std::vector<Pair> pairs;
	for (size_t i = 0; i + 1 < raw_terms.size(); ++i) {
		Pair p{ raw_terms[i] + " " + raw_terms[i + 1], raw_terms[i] + raw_terms[i + 1],
			std::max(w_of(raw_terms[i]), w_of(raw_terms[i + 1])) };
		bool dup = false;
		for (auto& q : pairs) dup = dup || (q.spaced == p.spaced && q.flat == p.flat && q.w == p.w);
		if (!dup) pairs.push_back(p);
	}
	// _query_path_weight
	std::set<std::string> words;
	for (auto& t : terms)
		for (auto& tok : search_tokens(t)) words.insert(tok);
	bool keep_tests = words.count("test") || words.count("tests") || words.count("testing") || words.count("testcase") ||
		words.count("unittest");
	bool keep_docs = !demote_docs || words.count("doc") || words.count("docs") || words.count("documentation") ||
		words.count("readme");
	auto weight_of = [&](NodeIndex n) {
		if (!path_weight) return 1.0;
		const Fields& f = idx.fields[n];
		if (!keep_tests && f.test_like) return 0.3;
		if (!keep_docs && f.doc_like) return 0.3;
		return 1.0;
	};
	struct Best { double neg_score; long long neg_deg; size_t len; std::string nid; NodeIndex node; };
	std::map<std::string, Best> best;
	auto key_less = [](const Best& a, const Best& b) {
		if (a.neg_score != b.neg_score) return a.neg_score < b.neg_score;
		if (a.neg_deg != b.neg_deg) return a.neg_deg < b.neg_deg;
		if (a.len != b.len) return a.len < b.len;
		return a.nid < b.nid;
	};
	for (NodeIndex n = 0; n < g.node_count(); ++n) {
		const Fields& f = idx.fields[n];
		const Node& d = g.node(n);
		double weight = weight_of(n);
		double score = 0;
		if (!joined.empty()) {
			if (joined == f.norm_label || joined == f.bare_label || joined == f.label_tokens || joined == f.nid_lower) {
				score += 1000.0 * 10 * joined_w;
			} else if (starts_with(f.norm_label, joined) || starts_with(f.bare_label, joined) || starts_with(f.label_tokens, joined)) {
				score += 100.0 * 10 * joined_w;
			} else {
				if (f.qual_tokens && f.qual_tokens <= 4 && !f.qual_tail.empty() && f.qual_tail == joined)
					score += 500.0 * joined_w / static_cast<double>(f.qual_tokens);
			}
		}
		for (const Pair& p : pairs) {
			if (p.spaced == f.label_tokens || p.flat == f.norm_label || p.flat == f.bare_label) score += 1000.0 * 5 * p.w;
			else if (starts_with(f.label_tokens, p.spaced) || starts_with(f.norm_label, p.flat)) score += 100.0 * 10 * p.w;
		}
		size_t matched = 0;
		double tiered = 0;
		for (const std::string& t : norm_terms) {
			double w = w_of(t);
			double tier = 0, substr = 0, src = 0, rat = 0;
			if (t == f.norm_label || t == f.bare_label) { tier = 1000.0 * w; ++matched; }
			else if (starts_with(f.norm_label, t) || starts_with(f.bare_label, t)) { tier = 100.0 * w; ++matched; }
			else if (contains(f.norm_label, t)) { substr = 1.0 * w; score += substr; ++matched; }
			if (contains(f.source, t)) { src = 0.5 * w; score += src; }
			if (!f.rationale.empty() && contains(f.rationale, t)) { rat = 0.75 * w; score += rat; }
			tiered += tier;
			if (per_term) {
				double single = 0;
				if (t == f.norm_label || t == f.bare_label || t == f.label_tokens || t == f.nid_lower) single = 1000.0 * 10 * w;
				else if (starts_with(f.norm_label, t) || starts_with(f.bare_label, t) || starts_with(f.label_tokens, t)) single = 100.0 * 10 * w;
				single += tier + substr + src + rat;
				single *= weight;
				if (single > 0) {
					Best b{ -single, -static_cast<long long>(idx.degree[n]), f.label_len, d.id, n };
					auto it = best.find(t);
					if (it == best.end() || key_less(b, it->second)) best[t] = b;
				}
			}
		}
		if (tiered != 0) {
			double cov = static_cast<double>(matched) / static_cast<double>(n_terms);
			score += tiered * (cov * cov);
		}
		score *= weight;
		if (score > 0) qs.ranked.push_back({ score, n });
	}
	std::stable_sort(qs.ranked.begin(), qs.ranked.end(), [&](const Scored& a, const Scored& b) {
		if (a.score != b.score) return a.score > b.score;
		if (idx.fields[a.node].label_len != idx.fields[b.node].label_len) return idx.fields[a.node].label_len < idx.fields[b.node].label_len;
		return g.node(a.node).id < g.node(b.node).id;
	});
	if (per_term && !best.empty()) {
		// dict insertion order = first term that found a node, in the terms' order
		for (const std::string& t : norm_terms) {
			auto it = best.find(t);
			if (it != best.end()) qs.best_by_term.emplace_back(t, it->second.node);
		}
		std::vector<std::pair<Best, std::string>> order;
		for (auto& [t, b] : best) order.emplace_back(b, t);
		std::stable_sort(order.begin(), order.end(), [&](const auto& a, const auto& b) {
			if (key_less(a.first, b.first)) return true;
			if (key_less(b.first, a.first)) return false;
			return a.second < b.second;
		});
		for (auto& [b, t] : order) qs.term_order.push_back(t);
	}
	return qs;
}

std::vector<NodeIndex> pick_seeds(const Graph& g, Index& idx, const std::vector<Scored>& scored,
	const std::vector<std::pair<std::string, NodeIndex>>& best_by_term, const std::vector<std::string>& term_order,
	size_t max_k = 3, double gap = 0.2) {
	std::vector<NodeIndex> seeds;
	if (scored.empty()) return seeds;
	auto key_of = [&](NodeIndex n) { const std::string& k = idx.fields[n].norm_label; return k.empty() ? g.node(n).id : k; };
	double top = scored[0].score;
	std::set<std::string> seen;
	for (const Scored& s : scored) {
		if (seeds.size() >= max_k) break;
		if (!seeds.empty() && s.score < top * gap) break;
		std::string key = key_of(s.node);
		if (seen.count(key)) continue;
		seen.insert(key);
		seeds.push_back(s.node);
	}
	if (!best_by_term.empty()) {
		std::vector<std::string> ordered;
		for (auto& t : term_order)
			for (auto& [bt, n] : best_by_term)
				if (bt == t) { ordered.push_back(t); break; }
		std::vector<std::string> rest;
		for (auto& [bt, n] : best_by_term)
			if (std::find(ordered.begin(), ordered.end(), bt) == ordered.end()) rest.push_back(bt);
		std::sort(rest.begin(), rest.end());
		for (auto& t : rest) ordered.push_back(t);
		for (auto& t : ordered) {
			NodeIndex n = kNoNode;
			for (auto& [bt, bn] : best_by_term)
				if (bt == t) n = bn;
			std::string key = key_of(n);
			if (std::find(seeds.begin(), seeds.end(), n) == seeds.end() && (!seen.count(key) || !contains(key, t))) {
				seen.insert(key);
				seeds.push_back(n);
			}
		}
	}
	return seeds;
}

// ---- node lookup (graphify's _find_node_tiers / _resolve_single_node) -------------------------------

struct Tiers { std::vector<NodeIndex> source_exact, exact, prefix, substring; };

Tiers find_tiers(const Graph& g, Index& idx, std::string_view label) {
	Tiers t;
	std::string term = join(search_tokens(label), " ");
	std::string norm_query = py_lower(strip_diacritics(label));
	size_t a = norm_query.find_first_not_of(" \t\r\n"), b = norm_query.find_last_not_of(" \t\r\n");
	norm_query = a == std::string::npos ? "" : norm_query.substr(a, b - a + 1);
	std::string scoped_symbol;
	if (label.find("::") != std::string_view::npos) {
		// path::symbol: the symbol among the nodes of files whose path ends with `path`
		size_t p = label.find("::");
		std::string path(label.substr(0, p)), symbol(label.substr(p + 2));
		auto trim = [](std::string s) {
			size_t x = s.find_first_not_of(" \t"), y = s.find_last_not_of(" \t");
			return x == std::string::npos ? std::string() : s.substr(x, y - x + 1);
		};
		path = trim(path);
		symbol = trim(symbol);
		if (!path.empty() && !symbol.empty()) {
			std::string sym = py_lower(symbol);
			std::string bare_sym = sym;
			while (!bare_sym.empty() && (bare_sym.back() == '(' || bare_sym.back() == ')')) bare_sym.pop_back();
			if (!bare_sym.empty() && bare_sym[0] == '.') bare_sym.erase(0, 1);
			for (NodeIndex n = 0; n < g.node_count(); ++n) {
				const Node& d = g.node(n);
				if (d.source_file.empty()) continue;
				if (!(d.source_file == path || ends_with(d.source_file, "/" + path))) continue;
				std::string bl = idx.fields[n].bare_label;
				if (!bl.empty() && bl[0] == '.') bl.erase(0, 1);
				if (bl == bare_sym || idx.fields[n].norm_label == sym) t.source_exact.push_back(n);
			}
			if (!t.source_exact.empty()) return t;
		}
	}
	if (term.empty()) return t;
	for (NodeIndex n = 0; n < g.node_count(); ++n) {
		const Fields& f = idx.fields[n];
		const std::string& nid_norm = f.nid_norm;
		if (term == f.source_tokens) t.source_exact.push_back(n);
		else if (term == f.norm_label || term == f.bare_label || term == f.label_tokens || term == f.nid_lower ||
			norm_query == f.norm_label || norm_query == f.bare_label || norm_query == nid_norm)
			t.exact.push_back(n);
		else if (starts_with(f.norm_label, term) || starts_with(f.bare_label, term) || starts_with(f.label_tokens, term) ||
			starts_with(f.nid_lower, term) || starts_with(f.norm_label, norm_query) || starts_with(f.bare_label, norm_query))
			t.prefix.push_back(n);
		else if (contains(f.norm_label, term) || contains(f.label_tokens, term) || contains(f.norm_label, norm_query))
			t.substring.push_back(n);
	}
	if (t.exact.size() > 1) {
		auto bare = [&](NodeIndex n) {
			std::string l = g.node(n).label;
			size_t x = l.find_first_not_of(" \t"), y = l.find_last_not_of(" \t");
			l = x == std::string::npos ? "" : l.substr(x, y - x + 1);
			while (!l.empty() && l[0] == '.') l.erase(0, 1);
			if (ends_with(l, "()")) l.resize(l.size() - 2);
			return l;
		};
		std::string wanted(label);
		while (!wanted.empty() && wanted[0] == '.') wanted.erase(0, 1);
		if (ends_with(wanted, "()")) wanted.resize(wanted.size() - 2);
		std::vector<NodeIndex> same;
		bool all_ci = true;
		for (NodeIndex n : t.exact) {
			if (bare(n) == wanted) same.push_back(n);
			all_ci = all_ci && py_lower(bare(n)) == py_lower(wanted);
		}
		if (same.size() == 1 && all_ci) {
			std::vector<NodeIndex> demoted;
			for (NodeIndex n : t.exact)
				if (n != same[0]) demoted.push_back(n);
			demoted.insert(demoted.end(), t.prefix.begin(), t.prefix.end());
			t.prefix = demoted;
			t.exact = same;
		}
	}
	if (!t.source_exact.empty()) {
		std::string qb = py_lower(strip_diacritics(basename(label)));
		std::vector<NodeIndex> preferred;
		for (NodeIndex n : t.source_exact) {
			if (g.node(n).source_location != "L1") continue;
			std::string lbl = py_lower(strip_diacritics(g.node(n).label));
			if (lbl == qb || ends_with(lbl, "/" + qb)) preferred.push_back(n);
		}
		if (preferred.size() == 1) {
			std::vector<NodeIndex> re = preferred;
			for (NodeIndex n : t.source_exact)
				if (n != preferred[0]) re.push_back(n);
			t.source_exact = re;
		}
	}
	return t;
}

std::string ambiguity_message(const Graph& g, std::string_view label, const std::vector<NodeIndex>& rivals) {
	std::string listing;
	for (size_t i = 0; i < rivals.size(); ++i) {
		const Node& d = g.node(rivals[i]);
		listing += (i ? "\n" : "") + std::string("  ") + (d.source_file.empty() ? d.id : d.source_file) + "\n    id: " + d.id;
	}
	std::string symbol = g.node(rivals[0]).label.empty() ? std::string(label) : g.node(rivals[0]).label;
	return "Ambiguous: '" + std::string(label) + "' matches " + std::to_string(rivals.size()) + " nodes in different files.\n" +
		listing + "\nRetry with path::symbol using one of the paths above (e.g. <path>::" + symbol + ") or the full node id.";
}

std::optional<std::string> tier_refusal(const Graph& g, std::string_view label, const std::vector<NodeIndex>& tier, bool file_query) {
	std::vector<NodeIndex> rivals;
	std::set<std::pair<std::string, std::string>> files;
	for (NodeIndex n : tier) {
		auto key = std::make_pair(extra_string(g.node(n).extra, "repo"), g.node(n).source_file);
		if (files.insert(key).second) rivals.push_back(n);
	}
	if (rivals.size() > 1) return ambiguity_message(g, label, rivals);
	if (tier.size() > 1 && !file_query) {
		const std::string& source = g.node(tier[0]).source_file;
		std::string where = source.empty() ? "with no source file" : "in " + source;
		std::string listing;
		for (size_t i = 0; i < tier.size(); ++i) {
			const Node& d = g.node(tier[i]);
			listing += (i ? "\n" : "") + std::string("  ") + (d.source_location.empty() ? d.label : d.source_location) + "\n    id: " + d.id;
		}
		return "Ambiguous: '" + std::string(label) + "' matches " + std::to_string(tier.size()) + " nodes " + where + ".\n" +
			listing + "\nRetry with the full node id.";
	}
	return std::nullopt;
}

std::string near_miss(const Graph& g, std::string_view label, const std::vector<NodeIndex>& hits) {
	std::string listing;
	for (size_t i = 0; i < hits.size() && i < 5; ++i) {
		const Node& d = g.node(hits[i]);
		std::string where = d.source_file;
		if (!d.source_location.empty()) where += (where.empty() ? "" : " ") + d.source_location;
		listing += (i ? "\n" : "") + std::string("  ") + sanitize(d.label.empty() ? d.id : d.label) + (where.empty() ? "" : "  " + sanitize(where));
	}
	if (hits.size() > 5) listing += "\n  ... and " + std::to_string(hits.size() - 5) + " more";
	const Node& first = g.node(hits[0]);
	std::string example = sanitize(first.label.empty() ? first.id : first.label);
	std::string form = first.source_file.empty() ? example : sanitize(first.source_file) + "::" + example;
	return "No exact match for '" + sanitize(label) + "'. These names contain it, but none is called that:\n" + listing +
		"\nRetry with the exact label, a path::symbol form (e.g. " + form + "), or the full node id.";
}

// (node, error)
std::pair<NodeIndex, std::string> resolve_single(const Graph& g, Index& idx, std::string_view label) {
	NodeIndex direct = g.find(label);
	if (direct != kNoNode) return { direct, {} };
	Tiers t = find_tiers(g, idx, label);
	if (t.source_exact.empty() && t.exact.empty() && t.prefix.empty()) {
		if (t.substring.empty()) return { kNoNode, "No node matching '" + std::string(label) + "' found." };
		return { kNoNode, near_miss(g, label, t.substring) };
	}
	const auto& tier = !t.source_exact.empty() ? t.source_exact : !t.exact.empty() ? t.exact : t.prefix;
	bool file_query = !t.source_exact.empty() && label.find("::") == std::string_view::npos;
	if (auto refusal = tier_refusal(g, label, tier, file_query)) return { kNoNode, *refusal };
	return { tier[0], {} };
}

// ---- traversal (graphify's _bfs / _dfs / _complete_induced_edges) ----------------------------------

struct View {
	const Graph* g = nullptr;
	std::vector<std::vector<std::pair<NodeIndex, uint32_t>>> own; // filtered adjacency (empty = g's)
	bool filtered = false;
	std::vector<size_t> degree;
	size_t hub = 50;
	size_t edges = 0;
	const std::vector<std::vector<std::pair<NodeIndex, uint32_t>>>* trav = nullptr;
	const std::vector<std::pair<NodeIndex, uint32_t>>& adj(NodeIndex n) const { return filtered ? own[n] : (*trav)[n]; }
};

View make_view(const Graph& g, Index& idx, const std::vector<std::string>& filters) {
	View v;
	v.g = &g;
	v.trav = &idx.trav;
	if (filters.empty()) {
		v.degree = idx.degree;
		v.hub = idx.hub_threshold;
		v.edges = g.edge_count();
		return v;
	}
	std::set<std::string> fs(filters.begin(), filters.end());
	std::set<std::string> relations;
	for (const char* h : { "inherits", "implements", "extends" })
		if (fs.count(h)) relations.insert(h);
	if (fs.count("call")) relations.insert("calls");
	v.filtered = true;
	v.own.assign(g.node_count(), {});
	std::vector<uint8_t> self(g.node_count(), 0);
	// H.edges() of the traversal view: each edge once, from the first of its ends in node order
	std::vector<char> done(g.node_count(), 0);
	for (NodeIndex a = 0; a < g.node_count(); ++a) {
		for (const auto& [b, e] : idx.trav[a]) {
			if (done[b]) continue;
			const Edge& d = g.edges()[e];
			if (!(fs.count(d.context) || relations.count(d.relation))) continue;
			v.own[a].emplace_back(b, e);
			if (a != b) v.own[b].emplace_back(a, e);
			else self[a] = 1;
			++v.edges;
		}
		done[a] = 1;
	}
	v.degree.resize(g.node_count());
	std::vector<size_t> degs;
	for (NodeIndex n = 0; n < g.node_count(); ++n) {
		v.degree[n] = v.own[n].size() + self[n];
		degs.push_back(v.degree[n]);
	}
	std::sort(degs.begin(), degs.end());
	if (!degs.empty()) v.hub = std::max<size_t>(50, degs[static_cast<size_t>(static_cast<double>(degs.size()) * 0.99)]);
	return v;
}

void complete_induced(const View& v, const std::set<NodeIndex>& visited, std::vector<std::pair<NodeIndex, NodeIndex>>& edges) {
	std::set<std::pair<NodeIndex, NodeIndex>> seen;
	for (auto [a, b] : edges) seen.insert({ std::min(a, b), std::max(a, b) });
	std::vector<NodeIndex> order(visited.begin(), visited.end());
	std::sort(order.begin(), order.end(), [&](NodeIndex a, NodeIndex b) { return v.g->node(a).id < v.g->node(b).id; });
	for (NodeIndex u : order)
		for (const auto& [w, e] : v.adj(u)) {
			if (w == u || !visited.count(w)) continue;
			auto key = std::make_pair(std::min(u, w), std::max(u, w));
			if (!seen.insert(key).second) continue;
			edges.emplace_back(u, w);
		}
}

void bfs(const View& v, const std::vector<NodeIndex>& start, int depth, std::set<NodeIndex>& visited,
	std::vector<std::pair<NodeIndex, NodeIndex>>& edges) {
	std::set<NodeIndex> seeds(start.begin(), start.end());
	visited = seeds;
	std::vector<NodeIndex> frontier;
	for (NodeIndex s : start)
		if (std::find(frontier.begin(), frontier.end(), s) == frontier.end()) frontier.push_back(s);
	for (int i = 0; i < depth; ++i) {
		std::vector<NodeIndex> next;
		std::unordered_set<NodeIndex> in_next;
		for (NodeIndex n : frontier) {
			if (!seeds.count(n) && v.degree[n] >= v.hub) continue;
			for (const auto& [w, e] : v.adj(n))
				if (!visited.count(w)) {
					if (in_next.insert(w).second) next.push_back(w);
					edges.emplace_back(n, w);
				}
		}
		for (NodeIndex w : next) visited.insert(w);
		frontier = std::move(next);
	}
	complete_induced(v, visited, edges);
}

void dfs(const View& v, const std::vector<NodeIndex>& start, int depth, std::set<NodeIndex>& visited,
	std::vector<std::pair<NodeIndex, NodeIndex>>& edges) {
	std::set<NodeIndex> seeds(start.begin(), start.end());
	std::vector<std::pair<NodeIndex, int>> stack;
	for (auto it = start.rbegin(); it != start.rend(); ++it) stack.emplace_back(*it, 0);
	while (!stack.empty()) {
		auto [n, d] = stack.back();
		stack.pop_back();
		if (visited.count(n) || d > depth) continue;
		visited.insert(n);
		if (!seeds.count(n) && v.degree[n] >= v.hub) continue;
		for (const auto& [w, e] : v.adj(n))
			if (!visited.count(w)) {
				stack.emplace_back(w, d + 1);
				edges.emplace_back(n, w);
			}
	}
	complete_induced(v, visited, edges);
}

std::string community_field(const Node& d) {
	std::string name = community_name(d);
	if (!name.empty()) return name;
	return d.community >= 0 ? std::to_string(d.community) : "";
}

std::string confidence_tag(const Edge& d) {
	if (!d.confidence.empty() && d.confidence != conf::Extracted && std::isfinite(d.confidence_score))
		return d.confidence + " " + py_fixed(d.confidence_score, 2);
	return d.confidence;
}

// graphify's _subgraph_to_text
std::string subgraph_text(const View& v, const std::set<NodeIndex>& nodes, const std::vector<std::pair<NodeIndex, NodeIndex>>& edges,
	size_t token_budget, const std::vector<NodeIndex>& seeds, const std::unordered_map<NodeIndex, double>* scores) {
	const Graph& g = *v.g;
	size_t char_budget = token_budget * 3;
	std::set<NodeIndex> seed_set(seeds.begin(), seeds.end());
	std::vector<NodeIndex> seed_hits;
	for (NodeIndex s : seeds)
		if (nodes.count(s)) seed_hits.push_back(s);
	std::unordered_map<NodeIndex, int> dist;
	for (NodeIndex s : seed_hits) dist[s] = 0;
	std::vector<NodeIndex> frontier = seed_hits;
	int hop = 0;
	while (!frontier.empty()) {
		++hop;
		std::vector<NodeIndex> nxt;
		for (NodeIndex n : frontier)
			for (const auto& [w, e] : v.adj(n))
				if (nodes.count(w) && !dist.count(w)) {
					dist[w] = hop;
					nxt.push_back(w);
				}
		frontier = std::move(nxt);
	}
	auto dist_of = [&](NodeIndex n) { auto it = dist.find(n); return it == dist.end() ? (1 << 30) : it->second; };
	std::vector<NodeIndex> rest;
	for (NodeIndex n : nodes)
		if (!seed_set.count(n)) rest.push_back(n);
	std::vector<NodeIndex> ordered;
	if (scores) {
		std::map<std::string, double> file_best;
		for (NodeIndex n : nodes) {
			auto it = scores->find(n);
			double sc = it == scores->end() ? 0.0 : it->second;
			if (sc > 0) {
				const std::string& f = g.node(n).source_file;
				if (sc > file_best[f]) file_best[f] = sc;
			}
		}
		std::vector<std::pair<std::string, double>> fb(file_best.begin(), file_best.end());
		std::sort(fb.begin(), fb.end(), [](const auto& a, const auto& b) { return a.second != b.second ? a.second > b.second : a.first < b.first; });
		std::map<std::string, size_t> rank;
		for (size_t i = 0; i < fb.size(); ++i) rank[fb[i].first] = i;
		size_t unranked = rank.size();
		auto key = [&](NodeIndex n) {
			auto it = scores->find(n);
			double sc = it == scores->end() ? 0.0 : it->second;
			size_t fr = unranked;
			if (sc > 0) {
				auto r = rank.find(g.node(n).source_file);
				if (r != rank.end()) fr = r->second;
			}
			return std::make_tuple(fr, -sc, dist_of(n), -static_cast<long long>(v.degree[n]));
		};
		std::unordered_map<NodeIndex, std::tuple<size_t, double, int, long long>> keys;
		for (NodeIndex n : nodes) keys.emplace(n, key(n));
		auto less = [&](NodeIndex a, NodeIndex b) {
			const auto& ka = keys[a];
			const auto& kb = keys[b];
			if (ka != kb) return ka < kb;
			return g.node(a).id < g.node(b).id;
		};
		std::stable_sort(seed_hits.begin(), seed_hits.end(), less);
		std::sort(rest.begin(), rest.end(), less);
	} else {
		std::sort(rest.begin(), rest.end(), [&](NodeIndex a, NodeIndex b) {
			auto ka = std::make_tuple(dist_of(a), -static_cast<long long>(v.degree[a]));
			auto kb = std::make_tuple(dist_of(b), -static_cast<long long>(v.degree[b]));
			if (ka != kb) return ka < kb;
			return g.node(a).id < g.node(b).id;
		});
	}
	ordered = seed_hits;
	ordered.insert(ordered.end(), rest.begin(), rest.end());

	std::vector<std::string> node_lines;
	size_t node_chars = 0;
	for (NodeIndex n : ordered) {
		const Node& d = g.node(n);
		std::string line = "NODE " + sanitize(d.label.empty() ? d.id : d.label) + " [src=" + sanitize(d.source_file) +
			" loc=" + sanitize(d.source_location) + " community=" + sanitize(community_field(d)) + "]";
		node_chars += py_len(line) + 1;
		node_lines.push_back(std::move(line));
	}
	size_t total_nodes = node_lines.size();
	auto truncated = [&](size_t shown, size_t cut_count, size_t full_budget, const std::string& body) {
		return "[!] TRUNCATED: showing " + std::to_string(shown) + " of " + std::to_string(total_nodes) + " nodes (~" +
			std::to_string(token_budget) + "-token budget). The answer may be among the " + std::to_string(cut_count) +
			" cut nodes \xe2\x80\x94 raise the token budget to " + std::to_string(full_budget) + " to get all " +
			std::to_string(total_nodes) + " (CLI: --budget " + std::to_string(full_budget) + ", MCP: token_budget=" +
			std::to_string(full_budget) + "). To narrow the result, lower the traversal depth or get_node for a specific symbol.\n\n" +
			body + "\n... (truncated \xe2\x80\x94 " + std::to_string(cut_count) + " more nodes cut by ~" + std::to_string(token_budget) + "-token budget)";
	};
	auto seed_block_end = [&](const std::vector<std::string>& lines) {
		size_t s = 0;
		for (size_t i = 0; i < seed_hits.size(); ++i) s += py_len(lines[i]) + 1;
		return s ? s - 1 : 0;
	};
	auto shown_count = [](std::string_view s) {
		return count_of(s, "\nNODE ") + (starts_with(s, "NODE ") ? 1 : 0);
	};
	if (total_nodes && node_chars - 1 > char_budget) {
		std::string block = join(node_lines, "\n");
		std::string_view head(block.data(), cp_offset(block, char_budget));
		size_t cut_cp = char_budget;
		size_t nl = head.rfind('\n');
		if (nl != std::string_view::npos && nl > 0) cut_cp = py_len(head.substr(0, nl));
		if (!seed_hits.empty()) cut_cp = std::max(cut_cp, seed_block_end(node_lines));
		std::string body = block.substr(0, cp_offset(block, cut_cp));
		size_t shown = shown_count(body);
		size_t cut_count = total_nodes - shown;
		if (cut_count > 0) {
			bool edge_present = false;
			for (auto [a, b] : edges)
				if (nodes.count(a) && nodes.count(b)) { edge_present = true; break; }
			size_t output_len = edge_present ? node_chars : node_chars - 1;
			size_t full_budget = (std::min(node_chars, output_len) + 2) / 3;
			return truncated(shown, cut_count, full_budget, body);
		}
	}
	std::vector<std::string> lines = node_lines;
	size_t edge_lines = 0;
	for (auto [u, w] : edges) {
		if (!nodes.count(u) || !nodes.count(w)) continue;
		uint32_t e = g.edge_between(u, w);
		if (e == kNoEdge) continue;
		const Edge& d = g.edges()[e];
		NodeIndex src = g.find(d.source), tgt = g.find(d.target);
		if (!((src == u && tgt == w) || (src == w && tgt == u))) { src = u; tgt = w; }
		std::string line = "EDGE " + sanitize(g.node(src).label.empty() ? g.node(src).id : g.node(src).label) + " --" +
			sanitize(d.relation) + " [" + sanitize(d.confidence) + (d.context.empty() ? "" : " context=" + sanitize(d.context)) +
			"]--> " + sanitize(g.node(tgt).label.empty() ? g.node(tgt).id : g.node(tgt).label);
		if (!d.source_location.empty()) line += " at=" + sanitize(d.source_file) + ":" + sanitize(d.source_location);
		lines.push_back(std::move(line));
		++edge_lines;
	}
	std::string output = join(lines, "\n");
	size_t out_len = py_len(output);
	if (out_len > char_budget) {
		std::string_view head(output.data(), cp_offset(output, char_budget));
		size_t cut_cp = char_budget;
		size_t nl = head.rfind('\n');
		if (nl != std::string_view::npos && nl > 0) cut_cp = py_len(head.substr(0, nl));
		if (!seed_hits.empty()) cut_cp = std::max(cut_cp, std::min(seed_block_end(lines), out_len));
		std::string body = output.substr(0, cp_offset(output, cut_cp));
		size_t shown = shown_count(body);
		size_t cut_count = total_nodes - shown;
		if (cut_count == 0) {
			return "[i] Complete answer over budget: all " + std::to_string(total_nodes) + " nodes and " +
				std::to_string(edge_lines) + " edges shown (~" + std::to_string(out_len / 3) + " tokens vs the requested ~" +
				std::to_string(token_budget) + "-token budget). Edges are never dropped once every node fits, so this is "
				"already the full answer \xe2\x80\x94 raising --budget further will not shrink it. Use a smaller traversal "
				"depth or get_node for a specific symbol to reduce size instead.\n\n" + output;
		}
		size_t full_budget = (std::min(node_chars, out_len) + 2) / 3;
		return truncated(shown, cut_count, full_budget, body);
	}
	return output;
}

std::vector<std::string> infer_filters(std::string_view question) {
	std::string q(question);
	for (char& c : q)
		if (c == '?' || c == ',') c = ' ';
	std::set<std::string> lowered;
	std::string cur;
	for (char c : q + " ") {
		if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
			if (!cur.empty()) lowered.insert(py_lower(strip_diacritics(cur)));
			cur.clear();
		} else cur += c;
	}
	static const std::vector<std::pair<std::string, std::vector<std::string>>> hints = {
		{ "call", { "call", "calls", "called", "caller", "callers", "invoke", "invokes", "invoked" } },
		{ "import", { "import", "imports", "imported", "module", "modules" } },
		{ "field", { "field", "fields", "member", "members", "property", "properties" } },
		{ "parameter_type", { "parameter", "parameters", "param", "params", "argument", "arguments" } },
		{ "return_type", { "return", "returns", "returned" } },
		{ "generic_arg", { "generic", "generics", "template", "templates" } },
	};
	std::vector<std::string> out;
	for (auto& [ctx, words] : hints)
		for (auto& w : words)
			if (lowered.count(w)) { out.push_back(ctx); break; }
	return out;
}

std::string normalize_filter(std::string key) {
	static const std::map<std::string, std::string> aliases = { { "param", "parameter_type" }, { "params", "parameter_type" },
		{ "parameter", "parameter_type" }, { "parameters", "parameter_type" }, { "argument", "parameter_type" },
		{ "arguments", "parameter_type" }, { "arg", "parameter_type" }, { "args", "parameter_type" },
		{ "return", "return_type" }, { "returns", "return_type" }, { "returned", "return_type" },
		{ "generic", "generic_arg" }, { "generics", "generic_arg" }, { "template", "generic_arg" },
		{ "templates", "generic_arg" }, { "annotation", "attribute" }, { "annotations", "attribute" },
		{ "decorator", "attribute" }, { "decorators", "attribute" }, { "calls", "call" }, { "called", "call" },
		{ "invoke", "call" }, { "invocation", "call" }, { "fields", "field" }, { "property", "field" },
		{ "properties", "field" }, { "member", "field" }, { "members", "field" }, { "imports", "import" },
		{ "imported", "import" }, { "module", "import" }, { "modules", "import" }, { "exports", "export" },
		{ "exported", "export" }, { "inherit", "inherits" }, { "inherited", "inherits" }, { "inheritance", "inherits" },
		{ "subclass", "inherits" }, { "subclasses", "inherits" }, { "superclass", "inherits" },
		{ "implements", "implements" }, { "implemented", "implements" }, { "interface", "implements" },
		{ "interfaces", "implements" }, { "extends", "extends" } };
	auto it = aliases.find(key);
	return it == aliases.end() ? key : it->second;
}

std::string render_query(const Graph& g, Index& idx, std::string_view question, const std::vector<NodeIndex>& start,
	const QueryOptions& opt, const std::unordered_map<NodeIndex, double>* scores) {
	std::vector<std::string> filters;
	std::string source;
	for (auto& f : opt.context_filters) {
		std::string key = py_lower(strip_diacritics(f));
		size_t a = key.find_first_not_of(" \t"), b = key.find_last_not_of(" \t");
		key = a == std::string::npos ? "" : normalize_filter(key.substr(a, b - a + 1));
		if (!key.empty() && std::find(filters.begin(), filters.end(), key) == filters.end()) filters.push_back(key);
	}
	if (!filters.empty()) source = "explicit";
	else {
		filters = infer_filters(question);
		if (!filters.empty()) source = "heuristic";
	}
	View v = make_view(g, idx, filters);
	std::set<NodeIndex> nodes;
	std::vector<std::pair<NodeIndex, NodeIndex>> edges;
	if (opt.mode == "dfs") dfs(v, start, opt.depth, nodes, edges);
	else bfs(v, start, opt.depth, nodes, edges);
	std::string mode = opt.mode == "dfs" ? "DFS" : "BFS";
	std::vector<std::string> labels;
	for (NodeIndex n : start) labels.push_back(g.node(n).label.empty() ? g.node(n).id : g.node(n).label);
	std::string header = "Traversal: " + mode + " depth=" + std::to_string(opt.depth) + " | Start: " + py_str_list(labels);
	if (!filters.empty()) {
		header += " | Context: " + join(filters, ", ") + " (" + source;
		if (v.edges == 0) header += ", matched 0 edges";
		header += ")";
	}
	header += " | " + std::to_string(nodes.size()) + " nodes found\n\n";
	return header + subgraph_text(v, nodes, edges, opt.token_budget, start, scores);
}

std::vector<std::string> neighbor_lines(const Graph& g, NodeIndex n, const std::string& rel_filter) {
	std::vector<std::string> out, in;
	auto at = [](const Edge& d) {
		return d.source_location.empty() ? std::string() : " at=" + sanitize(d.source_file) + ":" + sanitize(d.source_location);
	};
	const std::string& id = g.node(n).id;
	for (const auto& [w, e] : g.adjacent(n)) {
		const Edge& d = g.edges()[e];
		if (!rel_filter.empty() && !contains(py_lower(d.relation), rel_filter)) continue;
		const Node& other = g.node(w);
		std::string label = sanitize(other.label.empty() ? other.id : other.label);
		std::string tail = " [" + sanitize(d.relation) + "] [" + sanitize(confidence_tag(d)) + "]" + at(d);
		if (d.source == id) out.push_back("  --> " + label + tail);
		if (d.target == id) in.push_back("  <-- " + label + tail);
	}
	out.insert(out.end(), in.begin(), in.end());
	return out;
}

std::string cut_lines(const std::vector<std::string>& lines, size_t token_budget, const std::string& hint) {
	std::string output = join(lines, "\n");
	size_t char_budget = token_budget * 3;
	size_t len = py_len(output);
	if (len <= char_budget) return output;
	std::string_view head(output.data(), cp_offset(output, char_budget));
	size_t nl = head.rfind('\n');
	std::string kept = (nl != std::string_view::npos && nl > 0) ? std::string(head.substr(0, nl)) : std::string(head);
	size_t shown = count_of(kept, "\n") + 1;
	size_t cut = lines.size() - shown;
	size_t full = (len + 2) / 3;
	return "[!] TRUNCATED: showing " + std::to_string(shown) + " of " + std::to_string(lines.size()) + " lines (~" +
		std::to_string(token_budget) + "-token budget). Raise the token budget to " + std::to_string(full) + " to get all " +
		std::to_string(lines.size()) + " (token_budget=" + std::to_string(full) + "). " + hint + "\n\n" + kept +
		"\n... (truncated \xe2\x80\x94 " + std::to_string(cut) + " more lines cut by ~" + std::to_string(token_budget) +
		"-token budget. " + hint + ")";
}

int line_of(const Node& d) {
	if (d.line) return d.line;
	if (d.source_location.size() > 1 && d.source_location[0] == 'L') return std::atoi(d.source_location.c_str() + 1);
	return 0;
}

std::string loc_line(const Node& d) {
	int line = line_of(d);
	return d.source_file + (line ? ":" + std::to_string(line) : std::string()) + " " + (d.label.empty() ? d.id : d.label);
}

} // namespace

// ---- graphify's tools -----------------------------------------------------------------------------

std::string query_graph(const Graph& g, std::string_view question, const QueryOptions& opt) {
	auto idx = index_of(g);
	// _query_name_refusal: a literal node name shared by several nodes is refused like explain does
	{
		Tiers t = find_tiers(g, *idx, question);
		const auto& tier = !t.source_exact.empty() ? t.source_exact : t.exact;
		if (!tier.empty()) {
			bool file_query = !t.source_exact.empty() && question.find("::") == std::string_view::npos;
			auto refusal = tier_refusal(g, question, tier, file_query);
			if (refusal && starts_with(*refusal, "Ambiguous: ")) return *refusal;
		}
	}
	std::vector<std::string> terms = query_terms(question);
	QueryScores qs = score_query(g, *idx, terms, true, true);
	auto best = qs.best_by_term;
	bool intent = false, other = false;
	for (auto& [t, n] : best) intent = intent || relational_terms().count(t);
	for (auto& t : terms) other = other || !relational_terms().count(t);
	if (intent && other) {
		std::vector<std::pair<std::string, NodeIndex>> kept;
		for (auto& p : best)
			if (!relational_terms().count(p.first)) kept.push_back(p);
		best = kept;
	}
	std::vector<NodeIndex> seeds = pick_seeds(g, *idx, qs.ranked, best, qs.term_order);
	if (seeds.empty()) return "No matching nodes found.";
	std::unordered_map<NodeIndex, double> scores;
	for (auto& s : qs.ranked) scores.emplace(s.node, s.score);
	return render_query(g, *idx, question, seeds, opt, &scores);
}

std::string get_node(const Graph& g, std::string_view label) {
	if (label.empty()) return "Provide a node label or id (accepted keys: label, node_id, id).";
	auto idx = index_of(g);
	auto [n, err] = resolve_single(g, *idx, label);
	if (n == kNoNode) return err;
	const Node& d = g.node(n);
	std::string out = "Node: " + sanitize(d.label.empty() ? d.id : d.label) + "\n  ID: " + sanitize(d.id) + "\n  Source: " +
		sanitize(d.source_file) + " " + sanitize(d.source_location);
	out += "\n  Type: " + sanitize(d.file_type) + "\n  Community: " + sanitize(community_field(d)) + "\n  Degree: " +
		std::to_string(g.degree(n));
	return out;
}

std::string get_neighbors(const Graph& g, std::string_view label, std::string_view relation) {
	if (label.empty()) return "Provide a node label or id (accepted keys: label, node_id, id).";
	auto idx = index_of(g);
	auto [n, err] = resolve_single(g, *idx, label);
	if (n == kNoNode) return err;
	std::vector<std::string> lines = { "Neighbors of " + sanitize(g.node(n).label.empty() ? g.node(n).id : g.node(n).label) + ":" };
	for (auto& l : neighbor_lines(g, n, py_lower(relation))) lines.push_back(std::move(l));
	return cut_lines(lines, 2000, "Narrow with relation_filter or use get_node for a specific symbol");
}

std::string get_community(const Graph& g, int community) {
	std::vector<NodeIndex> members;
	for (NodeIndex n = 0; n < g.node_count(); ++n)
		if (g.node(n).community == community) members.push_back(n);
	if (members.empty()) return "Community " + std::to_string(community) + " not found.";
	std::string header = "Community " + std::to_string(community);
	std::string name = sanitize(community_name(g.node(members[0])));
	if (!name.empty() && name != header) header += " \xe2\x80\x94 " + name;
	std::vector<std::string> lines = { header + " (" + std::to_string(members.size()) + " nodes):" };
	for (NodeIndex n : members) {
		const Node& d = g.node(n);
		lines.push_back("  " + sanitize(d.label.empty() ? d.id : d.label) + " [" + sanitize(d.source_file) + "]");
	}
	return cut_lines(lines, 2000, "Raise token_budget or use get_node for specific members");
}

namespace {

std::string py_g(double v) {
	char buf[64];
	std::snprintf(buf, sizeof buf, "%g", v);
	return buf;
}

// graphify's _path_search_graph (directed): true direction, sorted, plus the implied reverse of
// every `contains` edge; successors in insertion order
struct PathGraph {
	size_t nodes = 0, edges = 0;
	std::vector<std::vector<NodeIndex>> succ;
};

std::shared_ptr<PathGraph> path_graph(const Graph& g) {
	static std::unordered_map<const Graph*, std::shared_ptr<PathGraph>> cache;
	std::lock_guard<std::mutex> lock(g_index_mutex);
	auto& slot = cache[&g];
	if (slot && slot->nodes == g.node_count() && slot->edges == g.edge_count()) return slot;
	auto pg = std::make_shared<PathGraph>();
	pg->nodes = g.node_count();
	pg->edges = g.edge_count();
	pg->succ.assign(g.node_count(), {});
	std::vector<std::pair<NodeIndex, NodeIndex>> fwd, rev;
	for (uint32_t e = 0; e < g.edge_count(); ++e) {
		const Edge& d = g.edges()[e];
		NodeIndex s = g.find(d.source), t = g.find(d.target);
		fwd.emplace_back(s, t);
		if (d.relation == rel::Contains) rev.emplace_back(t, s);
	}
	auto by_id = [&](const std::pair<NodeIndex, NodeIndex>& a, const std::pair<NodeIndex, NodeIndex>& b) {
		int c = g.node(a.first).id.compare(g.node(b.first).id);
		if (c) return c < 0;
		return g.node(a.second).id < g.node(b.second).id;
	};
	std::sort(fwd.begin(), fwd.end(), by_id);
	std::sort(rev.begin(), rev.end(), by_id);
	std::unordered_set<uint64_t> have;
	for (auto* list : { &fwd, &rev })
		for (auto [s, t] : *list)
			if (have.insert((static_cast<uint64_t>(s) << 32) | t).second) pg->succ[s].push_back(t);
	slot = pg;
	return pg;
}

int conf_rank(const std::string& c) {
	return c == conf::Extracted ? 3 : c == conf::Inferred ? 2 : c == conf::Ambiguous ? 1 : 0;
}

// graphify's _path_weakest key: (rank, score is None, score or 0, hop)
struct Weakest {
	int rank = 0; bool no_score = true; double score = 0; int hop = 0;
	std::string relation, confidence;
	bool operator<(const Weakest& o) const {
		if (rank != o.rank) return rank < o.rank;
		if (no_score != o.no_score) return no_score < o.no_score;
		if (score != o.score) return score < o.score;
		return hop < o.hop;
	}
};

std::optional<Weakest> path_weakest(const Graph& g, const std::vector<NodeIndex>& path) {
	std::optional<Weakest> weakest;
	for (size_t i = 0; i + 1 < path.size(); ++i) {
		uint32_t e = g.edge_between(path[i], path[i + 1]);
		if (e == kNoEdge) continue;
		const Edge& d = g.edges()[e];
		Weakest w;
		w.rank = conf_rank(d.confidence);
		w.no_score = d.confidence == conf::Extracted || !std::isfinite(d.confidence_score);
		w.score = w.no_score ? 0.0 : d.confidence_score;
		w.hop = static_cast<int>(i + 1);
		w.relation = d.relation.empty() ? "related" : d.relation;
		w.confidence = w.rank ? d.confidence : "";
		if (!weakest || w < *weakest) weakest = w;
	}
	return weakest;
}

bool known_words(const Graph& g, std::string_view query) {
	std::vector<std::string> tokens;
	for (auto& t : search_tokens(query))
		if (std::find(tokens.begin(), tokens.end(), t) == tokens.end()) tokens.push_back(t);
	if (tokens.empty()) return false;
	for (auto& token : tokens) {
		bool found = false;
		for (NodeIndex n = 0; n < g.node_count() && !found; ++n) {
			for (auto& t : search_tokens(g.node(n).id)) found = found || t == token;
			if (!found)
				for (auto& t : search_tokens(g.node(n).label)) found = found || t == token;
		}
		if (!found) return false;
	}
	return true;
}

std::string no_scoped_match(const Graph& g, const std::string& path_part, const std::string& symbol_part) {
	std::string symbol_term = join(search_tokens(symbol_part), " ");
	std::string norm_symbol = py_lower(strip_diacritics(symbol_part));
	size_t a = norm_symbol.find_first_not_of(" \t"), b = norm_symbol.find_last_not_of(" \t");
	norm_symbol = a == std::string::npos ? "" : norm_symbol.substr(a, b - a + 1);
	std::set<std::string> others;
	for (const Node& d : g.nodes()) {
		std::string norm = py_lower(strip_diacritics(d.label));
		std::string bare = norm;
		while (!bare.empty() && (bare.back() == '(' || bare.back() == ')')) bare.pop_back();
		std::string tokens = join(search_tokens(d.label), " ");
		if ((symbol_term == norm || symbol_term == bare || symbol_term == tokens || norm_symbol == norm || norm_symbol == bare) &&
			!d.source_file.empty())
			others.insert(d.source_file);
	}
	std::string msg = "No node matching '" + path_part + "::" + symbol_part + "' found; " + path_part + " defines no '" + symbol_part + "'.";
	for (auto& s : others) msg += "\n  defined in " + s;
	return msg;
}

} // namespace

std::string shortest_path(const Graph& g, std::string_view from, std::string_view to, int max_hops) {
	auto idx = index_of(g);
	// graphify's _resolve_path_endpoint: (node, scored, error)
	auto endpoint = [&](std::string_view q, std::vector<Scored>& scored, std::string& err) -> NodeIndex {
		NodeIndex direct = g.find(q);
		if (direct != kNoNode) return direct;
		Tiers t = find_tiers(g, *idx, q);
		const auto& hits = !t.source_exact.empty() ? t.source_exact : t.exact;
		if (!hits.empty()) {
			bool file_query = !t.source_exact.empty() && q.find("::") == std::string_view::npos;
			if (auto refusal = tier_refusal(g, q, hits, file_query)) { err = *refusal; return kNoNode; }
			return hits[0];
		}
		size_t sep = q.find("::");
		if (sep != std::string_view::npos) {
			auto trim = [](std::string s) {
				size_t x = s.find_first_not_of(" \t"), y = s.find_last_not_of(" \t");
				return x == std::string::npos ? std::string() : s.substr(x, y - x + 1);
			};
			std::string p = trim(std::string(q.substr(0, sep))), s = trim(std::string(q.substr(sep + 2)));
			if (!p.empty() && !s.empty()) { err = no_scoped_match(g, p, s); return kNoNode; }
		}
		std::vector<std::string> terms;
		{
			std::string cur;
			for (char c : std::string(q) + " ") {
				if (c == ' ' || c == '\t' || c == '\n' || c == '\r') { if (!cur.empty()) terms.push_back(py_lower(cur)); cur.clear(); }
				else cur += c;
			}
		}
		scored = score_query(g, *idx, terms, false, false).ranked;
		if (scored.empty() || !known_words(g, join(terms, " "))) { scored.clear(); return kNoNode; }
		auto qt = search_tokens(q);
		std::set<std::string> want(qt.begin(), qt.end());
		if (want.empty()) return scored[0].node;
		for (auto& s : scored) {
			auto lt = search_tokens(g.node(s.node).label.empty() ? g.node(s.node).id : g.node(s.node).label);
			std::set<std::string> have(lt.begin(), lt.end());
			if (std::includes(have.begin(), have.end(), want.begin(), want.end())) return s.node;
		}
		return scored[0].node;
	};
	std::string err;
	std::vector<Scored> ss, ts;
	NodeIndex s = endpoint(from, ss, err);
	if (!err.empty()) return err;
	if (s == kNoNode) return "No node matching source '" + std::string(from) + "' found.";
	NodeIndex t = endpoint(to, ts, err);
	if (!err.empty()) return err;
	if (t == kNoNode) return "No node matching target '" + std::string(to) + "' found.";
	if (s == t)
		return "'" + std::string(from) + "' and '" + std::string(to) + "' both resolved to the same node '" + g.node(s).id +
			"'. Use a more specific label or the exact node ID.";
	std::vector<std::string> warnings;
	for (auto [name, scored, nid] : { std::make_tuple("source", &ss, s), std::make_tuple("target", &ts, t) }) {
		if (scored->size() >= 2 && nid == (*scored)[0].node) {
			double top = (*scored)[0].score, runner = (*scored)[1].score;
			if (top > 0 && (top - runner) / top < 0.10)
				warnings.push_back(std::string("warning: ") + name + " match was ambiguous (top score " + py_g(top) + ", runner-up " + py_g(runner) + ")");
		}
	}
	// networkx predecessor() BFS, then all_shortest_paths' walk back from the target
	auto pg = path_graph(g);
	std::unordered_map<NodeIndex, std::vector<NodeIndex>> pred;
	std::unordered_map<NodeIndex, int> seen_level;
	pred[s] = {};
	seen_level[s] = 0;
	std::vector<NodeIndex> next_level = { s };
	for (int level = 1; !next_level.empty(); ++level) {
		std::vector<NodeIndex> this_level;
		this_level.swap(next_level);
		for (NodeIndex v : this_level)
			for (NodeIndex w : pg->succ[v]) {
				auto it = seen_level.find(w);
				if (it == seen_level.end()) { pred[w] = { v }; seen_level[w] = level; next_level.push_back(w); }
				else if (it->second == level) pred[w].push_back(v);
			}
	}
	const std::string& sl = g.node(s).label.empty() ? g.node(s).id : g.node(s).label;
	const std::string& tl = g.node(t).label.empty() ? g.node(t).id : g.node(t).label;
	if (!pred.count(t))
		return "No directed path found between '" + sl + "' and '" + tl + "'. Retry with undirected=true to search ignoring edge direction.";
	constexpr size_t kMaxPaths = 256;
	std::vector<std::vector<NodeIndex>> paths;
	{
		std::unordered_set<NodeIndex> seen = { t };
		std::vector<std::pair<NodeIndex, size_t>> stack = { { t, 0 } };
		long top = 0;
		while (top >= 0 && paths.size() <= kMaxPaths) {
			auto [node, i] = stack[static_cast<size_t>(top)];
			if (node == s) {
				std::vector<NodeIndex> p;
				for (long k = top; k >= 0; --k) p.push_back(stack[static_cast<size_t>(k)].first);
				paths.push_back(std::move(p));
			}
			const auto& pn = pred[node];
			if (pn.size() > i) {
				stack[static_cast<size_t>(top)].second = i + 1;
				NodeIndex nxt = pn[i];
				if (seen.count(nxt)) continue;
				seen.insert(nxt);
				++top;
				if (static_cast<size_t>(top) == stack.size()) stack.emplace_back(nxt, 0);
				else stack[static_cast<size_t>(top)] = { nxt, 0 };
			} else {
				seen.erase(node);
				--top;
			}
		}
	}
	bool capped = paths.size() > kMaxPaths;
	if (capped) paths.resize(kMaxPaths);
	size_t chosen = 0;
	std::pair<int, Weakest> best_key;
	for (size_t i = 0; i < paths.size(); ++i) {
		int penalty = 0;
		for (size_t k = 1; k + 1 < paths[i].size(); ++k) penalty += g.node(paths[i][k]).source_file.empty();
		auto w = path_weakest(g, paths[i]);
		Weakest key = w ? *w : Weakest{ -1, true, 0.0, 0, {}, {} };
		auto k = std::make_pair(penalty, key);
		if (i == 0 || k.first < best_key.first || (k.first == best_key.first && k.second < best_key.second)) {
			best_key = k;
			chosen = i;
		}
	}
	const auto& path = paths[chosen];
	int hops = static_cast<int>(path.size()) - 1;
	if (hops > max_hops) return "Path exceeds max_hops=" + std::to_string(max_hops) + " (" + std::to_string(hops) + " hops found).";
	std::string segs = sl;
	for (size_t i = 0; i + 1 < path.size(); ++i) {
		const Edge& d = g.edges()[g.edge_between(path[i], path[i + 1])];
		const Node& v = g.node(path[i + 1]);
		bool forward = d.source == g.node(path[i]).id;
		std::string relation = d.relation.empty() ? "related" : d.relation;
		std::string tag = d.confidence.empty() ? "" : " [" + confidence_tag(d) + "]";
		const std::string& vl = v.label.empty() ? v.id : v.label;
		segs += forward ? " --" + relation + tag + "--> " + vl : " <--" + relation + tag + "-- " + vl;
	}
	std::string summary;
	if (auto w = path_weakest(g, path)) {
		if (w->confidence.empty()) summary = "Path confidence: unknown (hop " + std::to_string(w->hop) + ": " + w->relation + " has no confidence tag)";
		else summary = "Path confidence: " + w->confidence + " (weakest hop " + std::to_string(w->hop) + ": " + w->relation +
			(w->no_score ? "" : ", score " + py_g(w->score)) + ")";
		if (paths.size() > 1)
			summary += " (weakest of " + (capped ? std::string("256+") : std::to_string(paths.size())) + " equal-length routes)";
	}
	std::string prefix;
	for (auto& w : warnings) prefix += w + "\n";
	return prefix + "Shortest path (" + std::to_string(hops) + " hops):\n  " + segs + (summary.empty() ? "" : "\n" + summary);
}

std::string god_nodes_text(const Graph& g, size_t top) {
	std::string out = "God nodes (most connected):";
	size_t i = 1;
	for (const GodNode& gn : god_nodes(g, top)) {
		const Node& d = g.node(gn.node);
		out += "\n  " + std::to_string(i++) + ". " + (d.label.empty() ? d.id : d.label) + " - " + std::to_string(gn.degree) + " edges";
	}
	return out;
}

std::string graph_stats(const Graph& g) {
	size_t ext = 0, inf = 0, amb = 0;
	for (const Edge& e : g.edges()) {
		if (e.confidence == conf::Extracted) ++ext;
		else if (e.confidence == conf::Inferred) ++inf;
		else if (e.confidence == conf::Ambiguous) ++amb;
	}
	std::set<int> communities;
	for (const Node& n : g.nodes())
		if (n.community >= 0) communities.insert(n.community);
	double total = static_cast<double>(g.edge_count() ? g.edge_count() : 1);
	std::string out = "Nodes: " + std::to_string(g.node_count()) + "\nEdges: " + std::to_string(g.edge_count()) +
		"\nCommunities: " + std::to_string(communities.size()) + "\nEXTRACTED: " +
		std::to_string(py_round_int(static_cast<double>(ext) / total * 100)) + "%\nINFERRED: " +
		std::to_string(py_round_int(static_cast<double>(inf) / total * 100)) + "%\nAMBIGUOUS: " +
		std::to_string(py_round_int(static_cast<double>(amb) / total * 100)) + "%\n";
	auto commit = g.meta.find("built_at_commit");
	if (commit != g.meta.end() && !commit->second.empty()) out += "Built at commit: " + commit->second + "\n";
	return out;
}

// ---- Odin's shorthands ("file:line label - why") -------------------------------------------------

std::vector<NodeIndex> find_nodes(const Graph& g, std::string_view label) {
	auto idx = index_of(g);
	std::vector<NodeIndex> out;
	NodeIndex direct = g.find(label);
	if (direct != kNoNode) out.push_back(direct);
	Tiers t = find_tiers(g, *idx, label);
	for (auto* tier : { &t.source_exact, &t.exact, &t.prefix, &t.substring })
		for (NodeIndex n : *tier)
			if (std::find(out.begin(), out.end(), n) == out.end()) out.push_back(n);
	return out;
}

namespace {

// calls in one direction, breadth first to `depth` (incoming = callers)
std::string call_walk(const Graph& g, std::string_view symbol, int depth, bool incoming) {
	auto idx = index_of(g);
	auto [start, err] = resolve_single(g, *idx, symbol);
	if (start == kNoNode) return err;
	std::vector<std::string> lines;
	std::vector<char> seen(g.node_count(), 0);
	seen[start] = 1;
	std::vector<NodeIndex> frontier = { start };
	for (int level = 1; level <= std::max(1, depth) && !frontier.empty(); ++level) {
		std::vector<NodeIndex> next;
		for (NodeIndex u : frontier) {
			const std::string& uid = g.node(u).id;
			for (const auto& [w, e] : g.adjacent(u)) {
				const Edge& d = g.edges()[e];
				if (d.relation != rel::Calls && d.relation != rel::IndirectCall) continue;
				bool ok = incoming ? d.target == uid && d.source != uid : d.source == uid && d.target != uid;
				if (!ok || seen[w]) continue;
				seen[w] = 1;
				next.push_back(w);
				const Node& other = g.node(w);
				std::string why = (incoming ? "calls " : "called by ") + (g.node(u).label.empty() ? uid : g.node(u).label);
				if (d.confidence != conf::Extracted) why += " (" + confidence_tag(d) + ")";
				if (level > 1) why += " [depth " + std::to_string(level) + "]";
				lines.push_back(loc_line(other) + " - " + why);
			}
		}
		frontier = std::move(next);
	}
	if (lines.empty()) return std::string(incoming ? "No callers of '" : "No callees of '") + std::string(symbol) + "' in the graph.";
	return cut_lines(lines, 2000, "Lower depth or ask about a more specific symbol");
}

// the nodes of a file given by path or by suffix
std::vector<NodeIndex> file_members(const Graph& g, std::string_view file) {
	std::string f(file);
	std::replace(f.begin(), f.end(), '\\', '/');
	while (starts_with(f, "./")) f.erase(0, 2);
	std::vector<NodeIndex> out;
	for (NodeIndex n = 0; n < g.node_count(); ++n) {
		const std::string& sf = g.node(n).source_file;
		if (!sf.empty() && (sf == f || ends_with(sf, "/" + f))) out.push_back(n);
	}
	return out;
}

} // namespace

std::string callers(const Graph& g, std::string_view symbol, int depth) { return call_walk(g, symbol, depth, true); }
std::string callees(const Graph& g, std::string_view symbol, int depth) { return call_walk(g, symbol, depth, false); }

std::string importers(const Graph& g, std::string_view file) {
	auto members = file_members(g, file);
	if (members.empty()) return "No file matching '" + std::string(file) + "' in the graph.";
	std::set<NodeIndex> in(members.begin(), members.end());
	std::map<std::string, std::string> by_file; // importing file -> line text
	for (NodeIndex m : members) {
		const std::string& mid = g.node(m).id;
		for (const auto& [w, e] : g.adjacent(m)) {
			const Edge& d = g.edges()[e];
			if (d.relation != rel::Imports && d.relation != rel::ImportsFrom && d.relation != "re_exports") continue;
			if (d.target != mid || in.count(w)) continue;
			const Node& other = g.node(w);
			std::string src = d.source_file.empty() ? other.source_file : d.source_file;
			if (by_file.count(src)) continue;
			int line = d.source_location.size() > 1 ? std::atoi(d.source_location.c_str() + 1) : line_of(other);
			by_file[src] = src + (line ? ":" + std::to_string(line) : std::string()) + " " +
				(other.label.empty() ? other.id : other.label) + " - " + d.relation + " " + (g.node(m).label.empty() ? mid : g.node(m).label);
		}
	}
	if (by_file.empty()) return "No importers of '" + std::string(file) + "' in the graph.";
	std::vector<std::string> lines;
	for (auto& [f, l] : by_file) lines.push_back(l);
	return cut_lines(lines, 2000, "Ask about one symbol of the file instead");
}

std::string tests_of(const Graph& g, std::string_view target) {
	auto idx = index_of(g);
	std::vector<NodeIndex> targets;
	auto members = file_members(g, target);
	if (!members.empty()) targets = members;
	else {
		auto [n, err] = resolve_single(g, *idx, target);
		if (n == kNoNode) return err;
		targets = { n };
	}
	std::set<NodeIndex> tset(targets.begin(), targets.end());
	std::map<NodeIndex, std::string> hits;
	for (NodeIndex t : targets) {
		const std::string& tid = g.node(t).id;
		for (const auto& [w, e] : g.adjacent(t)) {
			if (tset.count(w) || hits.count(w)) continue;
			const Edge& d = g.edges()[e];
			const Node& other = g.node(w);
			bool explicit_test = d.relation == rel::Tests && d.target == tid;
			bool test_caller = (d.relation == rel::Calls || d.relation == rel::IndirectCall || d.relation == rel::ImportsFrom ||
				d.relation == rel::Imports || d.relation == rel::Uses) && d.source != tid &&
				(is_test_path(other.source_file) || other.kind == "test");
			if (!explicit_test && !test_caller) continue;
			hits[w] = loc_line(other) + " - " + (explicit_test ? "tests " : d.relation + " ") + (g.node(t).label.empty() ? tid : g.node(t).label);
		}
	}
	if (hits.empty()) return "No tests of '" + std::string(target) + "' in the graph.";
	std::vector<std::string> lines;
	for (auto& [n, l] : hits) lines.push_back(l);
	std::sort(lines.begin(), lines.end());
	return cut_lines(lines, 2000, "Ask about one symbol instead of a whole file");
}

std::string outline(const Graph& g, std::string_view file) {
	auto members = file_members(g, file);
	if (members.empty()) return "No file matching '" + std::string(file) + "' in the graph.";
	std::stable_sort(members.begin(), members.end(), [&](NodeIndex a, NodeIndex b) {
		if (g.node(a).source_file != g.node(b).source_file) return g.node(a).source_file < g.node(b).source_file;
		return line_of(g.node(a)) < line_of(g.node(b));
	});
	std::vector<std::string> lines;
	for (NodeIndex n : members) {
		const Node& d = g.node(n);
		if (is_file_node_label(d.label, d.source_file) || d.file_type == "rationale") continue;
		std::string kind = d.kind;
		if (kind.empty()) {
			for (const auto& [w, e] : g.adjacent(n)) {
				const Edge& ed = g.edges()[e];
				if (ed.target == d.id && ed.relation == rel::Method) { kind = "method"; break; }
			}
			if (kind.empty()) kind = ends_with(d.label, "()") ? "function" : "symbol";
		}
		lines.push_back(loc_line(d) + " - " + kind);
	}
	if (lines.empty()) return "No symbols in '" + std::string(file) + "'.";
	return cut_lines(lines, 2000, "Ask about one symbol instead of the whole file");
}

} // namespace ed::graph
