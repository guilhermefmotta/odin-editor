// graphify's export.to_json and the reading side (networkx node_link_graph): graph.json in
// node-link form, byte-compatible with graphify's writer: each node's keys "id", "label" first and
// the rest sorted, each link's "source", "target", "relation" first, nodes and links ordered by
// their compact sort_keys JSON text, written compact with ensure_ascii, floats as Python's repr.
#include "graph/graph.hpp"
#include "graph/graph_internal.hpp"

#include <algorithm>
#include <thread>
#include <cmath>
#include <numeric>

namespace ed::graph {

using namespace detail;

namespace {

using KV = std::vector<std::pair<std::string, std::string>>; // key -> raw JSON (unicode kept)

std::string q(std::string_view s) {
	std::string out;
	json_quote(out, s, false);
	return out;
}

std::string num(double v) {
	if (!std::isfinite(v)) return "null";
	return py_repr(v);
}

// ---- a small JSON reader that keeps every value's raw text (numbers exactly as written, so a
// graph read and written again is byte-identical), and re-encodes raw values when needed ----------

struct Reader {
	std::string_view s;
	size_t i = 0;
	bool ok = true;
	void ws() {
		while (i < s.size() && (s[i] == ' ' || s[i] == '\n' || s[i] == '\r' || s[i] == '\t')) ++i;
	}
	bool eat(char c) {
		ws();
		if (i < s.size() && s[i] == c) { ++i; return true; }
		return false;
	}
	char peek() { ws(); return i < s.size() ? s[i] : '\0'; }
	static void put_utf8(std::string& out, uint32_t cp) {
		if (cp < 0x80) out += static_cast<char>(cp);
		else if (cp < 0x800) { out += static_cast<char>(0xc0 | (cp >> 6)); out += static_cast<char>(0x80 | (cp & 0x3f)); }
		else if (cp < 0x10000) {
			out += static_cast<char>(0xe0 | (cp >> 12));
			out += static_cast<char>(0x80 | ((cp >> 6) & 0x3f));
			out += static_cast<char>(0x80 | (cp & 0x3f));
		} else {
			out += static_cast<char>(0xf0 | (cp >> 18));
			out += static_cast<char>(0x80 | ((cp >> 12) & 0x3f));
			out += static_cast<char>(0x80 | ((cp >> 6) & 0x3f));
			out += static_cast<char>(0x80 | (cp & 0x3f));
		}
	}
	uint32_t hex4() {
		if (i + 4 > s.size()) { ok = false; return 0; }
		uint32_t v = 0;
		for (int k = 0; k < 4; ++k) {
			char c = s[i++];
			v <<= 4;
			if (c >= '0' && c <= '9') v |= c - '0';
			else if (c >= 'a' && c <= 'f') v |= c - 'a' + 10;
			else if (c >= 'A' && c <= 'F') v |= c - 'A' + 10;
			else ok = false;
		}
		return v;
	}
	std::string string() {
		std::string out;
		if (!eat('"')) { ok = false; return out; }
		while (i < s.size() && s[i] != '"') {
			char c = s[i++];
			if (c != '\\') { out += c; continue; }
			if (i >= s.size()) break;
			char e = s[i++];
			switch (e) {
			case 'n': out += '\n'; break;
			case 't': out += '\t'; break;
			case 'r': out += '\r'; break;
			case 'b': out += '\b'; break;
			case 'f': out += '\f'; break;
			case 'u': {
				uint32_t cp = hex4();
				if (cp >= 0xd800 && cp < 0xdc00 && i + 1 < s.size() && s[i] == '\\' && s[i + 1] == 'u') {
					i += 2;
					uint32_t lo = hex4();
					cp = 0x10000 + ((cp - 0xd800) << 10) + (lo - 0xdc00);
				}
				put_utf8(out, cp);
				break;
			}
			default: out += e;
			}
		}
		if (i >= s.size()) ok = false;
		else ++i;
		return out;
	}
	// skips a value, returns its raw text
	std::string_view value() {
		ws();
		size_t start = i;
		if (i >= s.size()) { ok = false; return {}; }
		char c = s[i];
		if (c == '"') string();
		else if (c == '{' || c == '[') {
			char close = c == '{' ? '}' : ']';
			++i;
			if (peek() == close) { ++i; return s.substr(start, i - start); }
			while (ok) {
				if (c == '{') { string(); if (!eat(':')) ok = false; }
				value();
				if (eat(',')) continue;
				if (eat(close)) break;
				ok = false;
			}
		} else {
			while (i < s.size() && s[i] != ',' && s[i] != '}' && s[i] != ']' && s[i] != ' ' && s[i] != '\n' &&
				s[i] != '\r' && s[i] != '\t')
				++i;
		}
		return s.substr(start, i - start);
	}
	// an object's members: fn(key, raw value) with the reader positioned on the value
	template <typename F> void object(F&& fn) {
		if (!eat('{')) { ok = false; return; }
		if (eat('}')) return;
		while (ok) {
			std::string key = string();
			if (!eat(':')) { ok = false; return; }
			fn(key);
			if (eat(',')) continue;
			if (eat('}')) return;
			ok = false;
		}
	}
	template <typename F> void array(F&& fn) {
		if (!eat('[')) { ok = false; return; }
		if (eat(']')) return;
		while (ok) {
			fn();
			if (eat(',')) continue;
			if (eat(']')) return;
			ok = false;
		}
	}
};

// `raw` (JSON text) written again with ensure_ascii and / or sorted keys, numbers as they are
void reencode(std::string& out, Reader& r, bool ascii, bool sort_keys) {
	char c = r.peek();
	if (c == '"') {
		json_quote(out, r.string(), ascii);
	} else if (c == '[') {
		out += '[';
		bool first = true;
		r.array([&] {
			if (!first) out += ',';
			first = false;
			reencode(out, r, ascii, sort_keys);
		});
		out += ']';
	} else if (c == '{') {
		std::vector<std::pair<std::string, std::string>> members;
		r.object([&](const std::string& key) {
			std::string v;
			reencode(v, r, ascii, sort_keys);
			members.emplace_back(key, std::move(v));
		});
		if (sort_keys)
			std::stable_sort(members.begin(), members.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
		out += '{';
		for (size_t k = 0; k < members.size(); ++k) {
			if (k) out += ',';
			json_quote(out, members[k].first, ascii);
			out += ':';
			out += members[k].second;
		}
		out += '}';
	} else {
		out.append(r.value());
	}
}

std::string raw_as(const std::string& raw, bool ascii, bool sort_keys) {
	bool plain = true;
	for (unsigned char c : raw)
		if ((c >= 0x80 && ascii) || ((c == '{') && sort_keys) || c == '\n' || c == ' ') { plain = false; break; }
	if (plain) return raw;
	Reader r{ raw };
	std::string out;
	reencode(out, r, ascii, sort_keys);
	return r.ok ? out : raw;
}

// compact form of a raw value (graph.json from other writers may be indented)
std::string compact(std::string_view raw) {
	for (char c : raw)
		if (c == ' ' || c == '\n' || c == '\t' || c == '\r') {
			Reader r{ raw };
			std::string out;
			reencode(out, r, false, false);
			return out;
		}
	return std::string(raw);
}

// a standard field graph.json did not have (from_json marks it "__absent:<key>") is not written
// back; one it had as null is written null ("__null:<key>")
bool absent(const std::vector<std::pair<std::string, std::string>>& extra, std::string_view key) {
	for (const auto& [k, v] : extra)
		if (k.size() == 9 + key.size() && k.compare(0, 9, "__absent:") == 0 && k.compare(9, std::string::npos, key) == 0) return true;
	return false;
}
bool null_field(const std::vector<std::pair<std::string, std::string>>& extra, std::string_view key) {
	for (const auto& [k, v] : extra)
		if (k.size() == 7 + key.size() && k.compare(0, 7, "__null:") == 0 && k.compare(7, std::string::npos, key) == 0) return true;
	return false;
}
void field(KV& kv, const std::vector<std::pair<std::string, std::string>>& extra, const char* key, const std::string& value) {
	if (absent(extra, key)) return;
	kv.emplace_back(key, null_field(extra, key) ? std::string("null") : q(value));
}

KV node_items(const Node& n) {
	KV kv;
	kv.emplace_back("id", q(n.id));
	field(kv, n.extra, "label", n.label);
	KV rest;
	bool has_community_name = false;
	for (const auto& [k, v] : n.extra) {
		if (k == "id" || k == "label" || k == "community" || k == "norm_label" || k.rfind("__", 0) == 0) continue;
		if (k == "community_name") has_community_name = true;
		rest.emplace_back(k, v);
	}
	rest.emplace_back("community", n.community >= 0 ? std::to_string(n.community) : "null");
	(void)has_community_name;
	field(rest, n.extra, "file_type", n.file_type);
	rest.emplace_back("norm_label", q(py_lower(strip_diacritics(n.label))));
	field(rest, n.extra, "source_file", n.source_file);
	field(rest, n.extra, "source_location", n.source_location);
	if (!n.kind.empty()) rest.emplace_back("kind", q(n.kind));
	if (!n.language.empty()) rest.emplace_back("language", q(n.language));
	if (n.line) rest.emplace_back("line", std::to_string(n.line));
	if (n.end_line) rest.emplace_back("end_line", std::to_string(n.end_line));
	std::stable_sort(rest.begin(), rest.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
	for (auto& p : rest) kv.push_back(std::move(p));
	return kv;
}

KV link_items(const Edge& e) {
	KV kv;
	kv.emplace_back("source", q(e.source));
	kv.emplace_back("target", q(e.target));
	kv.emplace_back("relation", q(e.relation));
	KV rest;
	for (const auto& [k, v] : e.extra) {
		if (k == "source" || k == "target" || k == "relation" || k == "_src" || k == "_tgt" || k.rfind("__", 0) == 0) continue;
		rest.emplace_back(k, v);
	}
	field(rest, e.extra, "confidence", e.confidence);
	double score = e.confidence_score;
	if (std::isnan(score)) // graphify's _CONFIDENCE_SCORE_DEFAULTS for a link without one
		score = e.confidence == conf::Inferred ? 0.55 : e.confidence == conf::Ambiguous ? 0.2 : 1.0;
	rest.emplace_back("confidence_score", num(score));
	if (!e.context.empty()) rest.emplace_back("context", q(e.context));
	field(rest, e.extra, "source_file", e.source_file);
	field(rest, e.extra, "source_location", e.source_location);
	if (!absent(e.extra, "weight")) rest.emplace_back("weight", num(e.weight));
	std::stable_sort(rest.begin(), rest.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
	for (auto& p : rest) kv.push_back(std::move(p));
	return kv;
}

std::string render(const KV& kv, bool ascii, bool sort_keys) {
	std::vector<const std::pair<std::string, std::string>*> order;
	for (const auto& p : kv) order.push_back(&p);
	if (sort_keys) std::stable_sort(order.begin(), order.end(), [](auto* a, auto* b) { return a->first < b->first; });
	std::string out = "{";
	bool first = true;
	for (const auto* p : order) {
		if (!first) out += ',';
		first = false;
		json_quote(out, p->first, ascii);
		out += ':';
		out += raw_as(p->second, ascii, sort_keys);
	}
	return out + "}";
}

// fn(i) for i in [0, n), on a few threads when n is large (each i writes only its own slot)
template <typename Fn> void parallel_for(size_t n, Fn&& fn) {
	unsigned hw = std::max(1u, std::thread::hardware_concurrency());
	size_t threads = n < 20000 ? 1 : std::min<size_t>(hw, 16);
	if (threads <= 1) {
		for (size_t i = 0; i < n; ++i) fn(i);
		return;
	}
	std::vector<std::thread> pool;
	size_t chunk = (n + threads - 1) / threads;
	for (size_t t = 0; t < threads; ++t)
		pool.emplace_back([&, t] {
			for (size_t i = t * chunk; i < std::min(n, (t + 1) * chunk); ++i) fn(i);
		});
	for (auto& th : pool) th.join();
}

void write_sorted(std::string& out, const std::vector<KV>& items) {
	std::vector<std::string> keys(items.size());
	parallel_for(items.size(), [&](size_t i) { keys[i] = render(items[i], false, true); });
	std::vector<size_t> order(items.size());
	std::iota(order.begin(), order.end(), 0);
	std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return keys[a] < keys[b]; });
	std::vector<std::string> rendered(items.size());
	parallel_for(items.size(), [&](size_t i) { rendered[i] = render(items[order[i]], true, false); });
	size_t total = 2;
	for (auto& r : rendered) total += r.size() + 1;
	out.reserve(out.size() + total);
	out += '[';
	for (size_t i = 0; i < rendered.size(); ++i) {
		if (i) out += ',';
		out += rendered[i];
	}
	out += ']';
}

} // namespace

std::string to_json(const Graph& graph) {
	std::vector<KV> nodes(graph.node_count()), links(graph.edge_count());
	parallel_for(nodes.size(), [&](size_t i) { nodes[i] = node_items(graph.nodes()[i]); });
	parallel_for(links.size(), [&](size_t i) { links[i] = link_items(graph.edges()[i]); });
	std::string out = "{\"directed\":false,\"multigraph\":false,\"graph\":{\"schema_version\":1";
	std::string commit;
	for (const auto& [k, v] : graph.meta) {
		if (k == "built_at_commit") { commit = v; continue; }
		if (k == "schema_version") continue;
		out += ',';
		json_quote(out, k, true);
		out += ':';
		json_quote(out, v, true);
	}
	out += "},\"nodes\":";
	write_sorted(out, nodes);
	out += ",\"links\":";
	write_sorted(out, links);
	out += ",\"hyperedges\":[]";
	if (!commit.empty()) {
		out += ",\"built_at_commit\":";
		json_quote(out, commit, true);
	}
	out += "}";
	return out;
}

std::optional<Graph> from_json(std::string_view text) {
	Reader r{ text };
	Graph g;
	auto as_string = [&](std::string_view raw) -> std::string {
		if (!raw.empty() && raw[0] == '"') {
			Reader sub{ raw };
			return sub.string();
		}
		if (raw == "null" || raw == "true" || raw == "false") return {};
		return std::string(raw); // a number id stays its text
	};
	auto as_number = [](std::string_view raw, double fallback) {
		if (raw.empty() || raw == "null" || raw[0] == '"') return fallback;
		return std::strtod(std::string(raw).c_str(), nullptr);
	};
	struct PendingLink { Edge e; };
	std::vector<Edge> links;
	bool any = false;
	r.object([&](const std::string& top) {
		any = true;
		if (top == "graph") {
			if (r.peek() != '{') { r.value(); return; }
			r.object([&](const std::string& k) {
				std::string_view raw = r.value();
				if (k == "hyperedges") return;
				if (!raw.empty() && raw[0] != '{' && raw[0] != '[') g.meta[k] = as_string(raw);
			});
		} else if (top == "built_at_commit") {
			g.meta["built_at_commit"] = as_string(r.value());
		} else if (top == "nodes") {
			if (r.peek() != '[') { r.value(); return; }
			r.array([&] {
				if (r.peek() != '{') { r.value(); return; }
				Node n;
				n.file_type.clear();
				bool has[4] = { false, false, false, false };
				bool null[4] = { false, false, false, false };
				bool has_id = false;
				r.object([&](const std::string& k) {
					std::string_view raw = r.value();
					int slot = k == "label" ? 0 : k == "file_type" ? 1 : k == "source_file" ? 2 : k == "source_location" ? 3 : -1;
					if (slot >= 0) { has[slot] = true; null[slot] = raw == "null"; }
					if (k == "id") { n.id = as_string(raw); has_id = true; }
					else if (k == "label") n.label = as_string(raw);
					else if (k == "file_type") n.file_type = as_string(raw);
					else if (k == "source_file") n.source_file = as_string(raw);
					else if (k == "source_location") n.source_location = as_string(raw);
					else if (k == "community") n.community = (raw.empty() || raw == "null") ? -1 : static_cast<int>(as_number(raw, -1));
					else if (k == "kind") n.kind = as_string(raw);
					else if (k == "language") n.language = as_string(raw);
					else if (k == "line") n.line = static_cast<int>(as_number(raw, 0));
					else if (k == "end_line") n.end_line = static_cast<int>(as_number(raw, 0));
					else if (k == "norm_label") return; // derived on write
					else n.extra.emplace_back(k, compact(raw));
				});
				if (!has_id) return;
				static const char* k_fields[4] = { "label", "file_type", "source_file", "source_location" };
				for (int f = 0; f < 4; ++f) {
					if (!has[f]) n.extra.emplace_back(std::string("__absent:") + k_fields[f], "");
					else if (null[f]) n.extra.emplace_back(std::string("__null:") + k_fields[f], "");
				}
				g.add_node(std::move(n));
			});
		} else if (top == "links" || (top == "edges" && links.empty())) {
			if (r.peek() != '[') { r.value(); return; }
			r.array([&] {
				if (r.peek() != '{') { r.value(); return; }
				Edge e;
				bool has_score = false;
				bool has[4] = { false, false, false, false };
				bool null[4] = { false, false, false, false };
				std::string src, tgt;
				r.object([&](const std::string& k) {
					std::string_view raw = r.value();
					int slot = k == "confidence" ? 0 : k == "source_file" ? 1 : k == "source_location" ? 2 : k == "weight" ? 3 : -1;
					if (slot >= 0) { has[slot] = true; null[slot] = raw == "null"; }
					if (k == "source") e.source = as_string(raw);
					else if (k == "target") e.target = as_string(raw);
					else if (k == "_src") src = as_string(raw);
					else if (k == "_tgt") tgt = as_string(raw);
					else if (k == "relation") e.relation = as_string(raw);
					else if (k == "confidence") e.confidence = as_string(raw);
					else if (k == "confidence_score") { e.confidence_score = as_number(raw, 1.0); has_score = raw != "null"; }
					else if (k == "source_file") e.source_file = as_string(raw);
					else if (k == "source_location") e.source_location = as_string(raw);
					else if (k == "weight") e.weight = as_number(raw, 1.0);
					else if (k == "context") e.context = as_string(raw);
					else e.extra.emplace_back(k, compact(raw));
				});
				if (!src.empty() && !tgt.empty()) { e.source = src; e.target = tgt; }
				static const char* k_fields[4] = { "confidence", "source_file", "source_location", "weight" };
				for (int f = 0; f < 4; ++f) {
					if (!has[f]) e.extra.emplace_back(std::string("__absent:") + k_fields[f], "");
					else if (null[f]) e.extra.emplace_back(std::string("__null:") + k_fields[f], "");
				}
				if (!has_score) e.confidence_score = std::nan(""); // absent: graphify's readers tell it apart
				links.push_back(std::move(e));
			});
		} else {
			r.value();
		}
	});
	if (!r.ok || !any) return std::nullopt;
	for (Edge& e : links) {
		for (const std::string* id : { &e.source, &e.target }) {
			if (id->empty() || g.find(*id) != kNoNode) continue;
			Node bare; // networkx node_link_graph adds a link's unknown end as a node without attributes
			bare.id = *id;
			bare.file_type.clear();
			for (const char* k : { "label", "file_type", "source_file", "source_location" })
				bare.extra.emplace_back(std::string("__absent:") + k, "");
			g.add_node(std::move(bare));
		}
		g.add_edge(std::move(e));
	}
	return g;
}

} // namespace ed::graph
