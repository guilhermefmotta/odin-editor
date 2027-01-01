// Internal helpers shared by build / cluster / analyze / report / export / query (not part of the
// contract in graph.hpp): Python's formatting and random numbers, where graphify's output depends
// on them, and small predicates graphify's modules share (analyze.py, build.py).
#pragma once

#include "graph/graph.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace ed::graph::detail {

// ---- Python formatting ------------------------------------------------------------------------
std::string py_repr(double value);            // repr(float): "1.0", "0.55", "1e-05"
std::string py_fixed(double value, int digits); // f"{value:.{digits}f}"
double py_round(double value, int digits);    // round(value, digits)
long long py_round_int(double value);         // round(value) (ties to even)
std::string py_thousands(long long value);    // f"{value:,}"
std::string py_str_list(const std::vector<std::string>& items); // str(['a', "b'c"])
std::string py_lower(std::string_view s);     // str.lower() for ASCII + Latin-1 / common ranges
std::string strip_diacritics(std::string_view s); // NFKD minus combining marks (Latin only)
size_t py_len(std::string_view utf8);         // len(str): code points

// JSON text (Python's json module): `ascii` = ensure_ascii
void json_quote(std::string& out, std::string_view s, bool ascii);

// ---- Python's random.Random (MT19937, seeded from an int like CPython) -----------------------
class PyRandom {
public:
	explicit PyRandom(uint64_t seed);
	uint32_t genrand();
	uint64_t getrandbits(int k);
	uint64_t randbelow(uint64_t n);
	template <typename T> void shuffle(std::vector<T>& x) {
		for (size_t i = x.size(); i-- > 1;) {
			size_t j = static_cast<size_t>(randbelow(i + 1));
			std::swap(x[i], x[j]);
		}
	}
	std::vector<size_t> sample(size_t n, size_t k); // indices random.sample(range(n), k) picks
private:
	uint32_t mt_[624];
	int index_ = 625;
	void init_genrand(uint32_t s);
	void init_by_array(const std::vector<uint32_t>& key);
};

// ---- graphify predicates (analyze.py, build.py) ------------------------------------------------
std::string basename(std::string_view path);
std::string suffix_lower(std::string_view path); // Path(p).suffix.lower()
bool is_file_node_label(std::string_view label, std::string_view source_file);
bool is_file_node(const Graph& g, NodeIndex n);
bool is_concept_node(const Graph& g, NodeIndex n);
bool is_ast_tier(const Node& node);
bool is_contains_only_ast_node(const Graph& g, NodeIndex n);
bool is_json_key_node(const Graph& g, NodeIndex n);
const std::string* extra_of(const std::vector<std::pair<std::string, std::string>>& extra,
	std::string_view key);  // raw JSON value, null when absent
std::string extra_string(const std::vector<std::pair<std::string, std::string>>& extra,
	std::string_view key);  // a string value unquoted ("" when absent / not a string)

// networkx's G.edges() order: every edge once, from the first of its ends in node order
std::vector<uint32_t> nx_edge_order(const Graph& g);
// the node's community label (graphify's community_name, kept in Node::extra by cluster() and
// from_json), "" when none
std::string community_name(const Node& node);
void set_extra(std::vector<std::pair<std::string, std::string>>& extra, std::string key, std::string raw_json);

} // namespace ed::graph::detail
