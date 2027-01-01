// Internal helpers of the code graph (graph_internal.hpp): Python's float formatting, rounding and
// random numbers (graphify's reports and clustering depend on their exact behaviour), JSON quoting
// as Python's json module does it, and graphify's shared node predicates.
#include "graph/graph_internal.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <unordered_map>

namespace ed::graph::detail {

// ---- Python formatting ------------------------------------------------------------------------

static std::string py_repr_uncached(double v);

std::string py_repr(double v) {
	// graphs repeat a handful of values (weights, confidence scores): remember them per thread
	thread_local std::unordered_map<uint64_t, std::string> cache;
	uint64_t bits;
	std::memcpy(&bits, &v, sizeof bits);
	auto it = cache.find(bits);
	if (it != cache.end()) return it->second;
	std::string out = py_repr_uncached(v);
	if (cache.size() < 4096) cache.emplace(bits, out);
	return out;
}

static std::string py_repr_uncached(double v) {
	if (std::isnan(v)) return "nan";
	if (std::isinf(v)) return v < 0 ? "-inf" : "inf";
	if (v == 0) return std::signbit(v) ? "-0.0" : "0.0";
	char buf[64];
	auto res = std::to_chars(buf, buf + sizeof buf, v, std::chars_format::scientific);
	std::string s(buf, res.ptr);
	// "-d.ddde+XX"
	bool neg = false;
	if (!s.empty() && s[0] == '-') { neg = true; s.erase(0, 1); }
	size_t e = s.find('e');
	std::string mant = s.substr(0, e);
	int exp = std::atoi(s.c_str() + e + 1);
	std::string digits;
	for (char c : mant)
		if (c != '.') digits += c;
	while (digits.size() > 1 && digits.back() == '0') digits.pop_back();
	std::string out;
	if (exp >= -4 && exp < 16) {
		if (exp >= 0) {
			if (static_cast<int>(digits.size()) <= exp + 1) {
				out = digits + std::string(exp + 1 - digits.size(), '0') + ".0";
			} else {
				out = digits.substr(0, exp + 1) + "." + digits.substr(exp + 1);
			}
		} else {
			out = "0." + std::string(-exp - 1, '0') + digits;
		}
	} else {
		out = digits.substr(0, 1);
		if (digits.size() > 1) out += "." + digits.substr(1);
		char eb[16];
		std::snprintf(eb, sizeof eb, "e%c%02d", exp < 0 ? '-' : '+', exp < 0 ? -exp : exp);
		out += eb;
	}
	return neg ? "-" + out : out;
}

std::string py_fixed(double v, int digits) {
	char buf[64];
	std::snprintf(buf, sizeof buf, "%.*f", digits, v);
	return buf;
}

double py_round(double v, int digits) {
	// CPython rounds through the correctly rounded decimal string
	char buf[64];
	std::snprintf(buf, sizeof buf, "%.*f", digits, v);
	return std::strtod(buf, nullptr);
}

long long py_round_int(double v) { return static_cast<long long>(std::nearbyint(v)); }

std::string py_thousands(long long v) {
	std::string s = std::to_string(v < 0 ? -v : v);
	std::string out;
	int n = 0;
	for (size_t i = s.size(); i-- > 0;) {
		out += s[i];
		if (++n % 3 == 0 && i > 0) out += ',';
	}
	if (v < 0) out += '-';
	std::reverse(out.begin(), out.end());
	return out;
}

std::string py_str_list(const std::vector<std::string>& items) {
	std::string out = "[";
	for (size_t i = 0; i < items.size(); ++i) {
		if (i) out += ", ";
		const std::string& s = items[i];
		bool has_single = s.find('\'') != std::string::npos;
		bool has_double = s.find('"') != std::string::npos;
		char q = (has_single && !has_double) ? '"' : '\'';
		out += q;
		for (unsigned char c : s) {
			if (c == '\\') out += "\\\\";
			else if (c == static_cast<unsigned char>(q)) { out += '\\'; out += static_cast<char>(c); }
			else if (c == '\n') out += "\\n";
			else if (c == '\r') out += "\\r";
			else if (c == '\t') out += "\\t";
			else if (c < 0x20 || c == 0x7f) {
				char b[8];
				std::snprintf(b, sizeof b, "\\x%02x", c);
				out += b;
			} else out += static_cast<char>(c);
		}
		out += q;
	}
	return out + "]";
}

namespace {

// UTF-8 decode / encode
uint32_t decode(std::string_view s, size_t& i) {
	unsigned char c = static_cast<unsigned char>(s[i]);
	if (c < 0x80) { ++i; return c; }
	int len = (c >= 0xf0) ? 4 : (c >= 0xe0) ? 3 : (c >= 0xc0) ? 2 : 1;
	if (len == 1 || i + len > s.size()) { ++i; return 0xfffd; }
	uint32_t cp = c & (0x7f >> len);
	for (int k = 1; k < len; ++k) cp = (cp << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3f);
	i += len;
	return cp;
}

void encode(std::string& out, uint32_t cp) {
	if (cp < 0x80) out += static_cast<char>(cp);
	else if (cp < 0x800) {
		out += static_cast<char>(0xc0 | (cp >> 6));
		out += static_cast<char>(0x80 | (cp & 0x3f));
	} else if (cp < 0x10000) {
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

uint32_t lower_cp(uint32_t c) {
	if (c >= 'A' && c <= 'Z') return c + 32;
	if (c < 0x80) return c;
	if ((c >= 0xc0 && c <= 0xde && c != 0xd7)) return c + 32;
	if (c >= 0x100 && c <= 0x17f && c != 0x130 && c != 0x131 && c != 0x138 && c != 0x149 && c != 0x178 && c != 0x17f) {
		if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17e)) return (c % 2 == 1) ? c + 1 : c;
		return (c % 2 == 0) ? c + 1 : c;
	}
	if (c == 0x178) return 0xff;
	if (c >= 0x391 && c <= 0x3ab && c != 0x3a2) return c + 32;
	if (c >= 0x410 && c <= 0x42f) return c + 32;
	if (c >= 0x400 && c <= 0x40f) return c + 80;
	return c;
}

// the base letter of a precomposed Latin letter (NFKD's first code point), 0 = none
uint32_t latin_base(uint32_t c) {
	static const char* k_c0 = "AAAAAAACEEEEIIIIDNOOOOO*OUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";
	if (c >= 0xc0 && c <= 0xff) {
		char b = k_c0[c - 0xc0];
		if (c == 0xc6 || c == 0xe6 || c == 0xd0 || c == 0xf0 || c == 0xd8 || c == 0xf8 || c == 0xde ||
			c == 0xfe || c == 0xdf || c == 0xd7 || c == 0xf7)
			return 0; // no decomposition
		return static_cast<unsigned char>(b);
	}
	if (c >= 0x100 && c <= 0x17f) {
		static const char* k_ext =
			"AaAaAaCcCcCcCcDdDdEeEeEeEeEeGgGgGgGgHhHhIiIiIiIiIiJjJjKkkLlLlLlLlLlNnNnNnnNnOoOoOoOoRrRrRrSsSsSsSsTtTtTtUuUuUuUuUuUuWwYyYZzZzZzs";
		uint32_t i = c - 0x100;
		if (c == 0x110 || c == 0x111 || c == 0x126 || c == 0x127 || c == 0x131 || c == 0x132 ||
			c == 0x133 || c == 0x138 || c == 0x13f || c == 0x140 || c == 0x141 || c == 0x142 ||
			c == 0x149 || c == 0x14a || c == 0x14b || c == 0x152 || c == 0x153 || c == 0x166 || c == 0x167)
			return 0;
		if (i < std::strlen(k_ext)) return static_cast<unsigned char>(k_ext[i]);
	}
	return 0;
}

bool combining(uint32_t c) {
	return (c >= 0x300 && c <= 0x36f) || (c >= 0x1ab0 && c <= 0x1aff) || (c >= 0x1dc0 && c <= 0x1dff) ||
		(c >= 0x20d0 && c <= 0x20ff) || (c >= 0xfe20 && c <= 0xfe2f);
}

} // namespace

std::string py_lower(std::string_view s) {
	std::string out;
	out.reserve(s.size());
	for (size_t i = 0; i < s.size();) {
		unsigned char c = static_cast<unsigned char>(s[i]);
		if (c < 0x80) {
			out += static_cast<char>((c >= 'A' && c <= 'Z') ? c + 32 : c);
			++i;
			continue;
		}
		encode(out, lower_cp(decode(s, i)));
	}
	return out;
}

std::string strip_diacritics(std::string_view s) {
	bool ascii = true;
	for (unsigned char c : s)
		if (c >= 0x80) { ascii = false; break; }
	if (ascii) return std::string(s);
	std::string out;
	for (size_t i = 0; i < s.size();) {
		uint32_t cp = decode(s, i);
		if (combining(cp)) continue;
		// NFKD compatibility forms common in code and docs
		switch (cp) {
		case 0x2026: out += "..."; continue;
		case 0x2025: out += ".."; continue;
		case 0x2024: out += "."; continue;
		case 0x00a0: case 0x2002: case 0x2003: case 0x2004: case 0x2005: case 0x2006: case 0x2007:
		case 0x2008: case 0x2009: case 0x200a: case 0x202f: case 0x205f: case 0x3000: out += ' '; continue;
		case 0x2122: out += "TM"; continue;
		case 0xfb00: out += "ff"; continue;
		case 0xfb01: out += "fi"; continue;
		case 0xfb02: out += "fl"; continue;
		case 0xfb03: out += "ffi"; continue;
		case 0xfb04: out += "ffl"; continue;
		case 0x00b2: out += '2'; continue;
		case 0x00b3: out += '3'; continue;
		case 0x00b9: out += '1'; continue;
		case 0x2070: out += '0'; continue;
		default: break;
		}
		if (cp >= 0xff01 && cp <= 0xff5e) { out += static_cast<char>(cp - 0xff01 + 0x21); continue; }
		if (cp >= 0x2074 && cp <= 0x2079) { out += static_cast<char>('4' + (cp - 0x2074)); continue; }
		if (cp >= 0x2080 && cp <= 0x2089) { out += static_cast<char>('0' + (cp - 0x2080)); continue; }
		uint32_t base = latin_base(cp);
		encode(out, base ? base : cp);
	}
	return out;
}

size_t py_len(std::string_view s) {
	size_t n = 0;
	for (unsigned char c : s)
		if ((c & 0xc0) != 0x80) ++n;
	return n;
}

void json_quote(std::string& out, std::string_view s, bool ascii) {
	out += '"';
	for (size_t i = 0; i < s.size();) {
		unsigned char c = static_cast<unsigned char>(s[i]);
		if (c < 0x80) {
			++i;
			switch (c) {
			case '"': out += "\\\""; break;
			case '\\': out += "\\\\"; break;
			case '\n': out += "\\n"; break;
			case '\r': out += "\\r"; break;
			case '\t': out += "\\t"; break;
			case '\b': out += "\\b"; break;
			case '\f': out += "\\f"; break;
			default:
				if (c < 0x20) {
					char b[8];
					std::snprintf(b, sizeof b, "\\u%04x", c);
					out += b;
				} else out += static_cast<char>(c);
			}
			continue;
		}
		if (!ascii) {
			size_t start = i;
			decode(s, i);
			out.append(s.substr(start, i - start));
			continue;
		}
		uint32_t cp = decode(s, i);
		char b[16];
		if (cp >= 0x10000) {
			cp -= 0x10000;
			std::snprintf(b, sizeof b, "\\u%04x\\u%04x", 0xd800 + (cp >> 10), 0xdc00 + (cp & 0x3ff));
		} else {
			std::snprintf(b, sizeof b, "\\u%04x", cp);
		}
		out += b;
	}
	out += '"';
}

// ---- Python's random.Random ---------------------------------------------------------------------

PyRandom::PyRandom(uint64_t seed) {
	std::vector<uint32_t> key;
	if (seed == 0) key.push_back(0);
	while (seed) {
		key.push_back(static_cast<uint32_t>(seed & 0xffffffffu));
		seed >>= 32;
	}
	init_by_array(key);
}

void PyRandom::init_genrand(uint32_t s) {
	mt_[0] = s;
	for (int i = 1; i < 624; ++i) mt_[i] = 1812433253u * (mt_[i - 1] ^ (mt_[i - 1] >> 30)) + static_cast<uint32_t>(i);
	index_ = 624;
}

void PyRandom::init_by_array(const std::vector<uint32_t>& key) {
	init_genrand(19650218u);
	size_t i = 1, j = 0;
	size_t len = key.size();
	for (size_t k = (624 > len ? 624 : len); k; --k) {
		mt_[i] = (mt_[i] ^ ((mt_[i - 1] ^ (mt_[i - 1] >> 30)) * 1664525u)) + key[j] + static_cast<uint32_t>(j);
		++i; ++j;
		if (i >= 624) { mt_[0] = mt_[623]; i = 1; }
		if (j >= len) j = 0;
	}
	for (size_t k = 623; k; --k) {
		mt_[i] = (mt_[i] ^ ((mt_[i - 1] ^ (mt_[i - 1] >> 30)) * 1566083941u)) - static_cast<uint32_t>(i);
		++i;
		if (i >= 624) { mt_[0] = mt_[623]; i = 1; }
	}
	mt_[0] = 0x80000000u;
	index_ = 624;
}

uint32_t PyRandom::genrand() {
	static const uint32_t mag01[2] = { 0u, 0x9908b0dfu };
	if (index_ >= 624) {
		int kk = 0;
		uint32_t y;
		for (; kk < 624 - 397; ++kk) {
			y = (mt_[kk] & 0x80000000u) | (mt_[kk + 1] & 0x7fffffffu);
			mt_[kk] = mt_[kk + 397] ^ (y >> 1) ^ mag01[y & 1u];
		}
		for (; kk < 623; ++kk) {
			y = (mt_[kk] & 0x80000000u) | (mt_[kk + 1] & 0x7fffffffu);
			mt_[kk] = mt_[kk + (397 - 624)] ^ (y >> 1) ^ mag01[y & 1u];
		}
		y = (mt_[623] & 0x80000000u) | (mt_[0] & 0x7fffffffu);
		mt_[623] = mt_[396] ^ (y >> 1) ^ mag01[y & 1u];
		index_ = 0;
	}
	uint32_t y = mt_[index_++];
	y ^= (y >> 11);
	y ^= (y << 7) & 0x9d2c5680u;
	y ^= (y << 15) & 0xefc60000u;
	y ^= (y >> 18);
	return y;
}

uint64_t PyRandom::getrandbits(int k) {
	if (k <= 0) return 0;
	if (k <= 32) return genrand() >> (32 - k);
	// CPython fills 32-bit words from the least significant end
	uint64_t out = 0;
	int shift = 0;
	while (k > 0) {
		uint32_t r = genrand();
		if (k < 32) r >>= (32 - k);
		out |= static_cast<uint64_t>(r) << shift;
		shift += 32;
		k -= 32;
	}
	return out;
}

uint64_t PyRandom::randbelow(uint64_t n) {
	if (n == 0) return 0;
	int k = 0;
	for (uint64_t t = n; t; t >>= 1) ++k;
	uint64_t r = getrandbits(k);
	while (r >= n) r = getrandbits(k);
	return r;
}

std::vector<size_t> PyRandom::sample(size_t n, size_t k) {
	std::vector<size_t> result(k);
	size_t setsize = 21;
	if (k > 5) setsize += static_cast<size_t>(std::pow(4.0, std::ceil(std::log(static_cast<double>(k * 3)) / std::log(4.0))));
	if (n <= setsize) {
		std::vector<size_t> pool(n);
		for (size_t i = 0; i < n; ++i) pool[i] = i;
		for (size_t i = 0; i < k; ++i) {
			size_t j = static_cast<size_t>(randbelow(n - i));
			result[i] = pool[j];
			pool[j] = pool[n - i - 1];
		}
	} else {
		std::vector<char> selected(n, 0);
		for (size_t i = 0; i < k; ++i) {
			size_t j = static_cast<size_t>(randbelow(n));
			while (selected[j]) j = static_cast<size_t>(randbelow(n));
			selected[j] = 1;
			result[i] = j;
		}
	}
	return result;
}

// ---- graphify predicates ------------------------------------------------------------------------

std::string basename(std::string_view path) {
	size_t p = path.find_last_of("/\\");
	return std::string(p == std::string_view::npos ? path : path.substr(p + 1));
}

std::string suffix_lower(std::string_view path) {
	std::string name = basename(path);
	size_t dot = name.rfind('.');
	if (dot == std::string::npos || dot == 0 || dot + 1 == name.size()) return {};
	return py_lower(name.substr(dot));
}

bool is_file_node_label(std::string_view label, std::string_view source_file) {
	if (label.empty() || source_file.empty()) return false;
	std::string sf(source_file);
	std::replace(sf.begin(), sf.end(), '\\', '/');
	size_t slash = sf.rfind('/');
	std::string_view base = slash == std::string::npos ? std::string_view(sf) : std::string_view(sf).substr(slash + 1);
	if (label == base) return true;
	if (label.find('/') == std::string_view::npos) return false;
	if (sf == label) return true;
	std::string tail = "/" + std::string(label);
	return sf.size() >= tail.size() && sf.compare(sf.size() - tail.size(), tail.size(), tail) == 0;
}

namespace {
bool plain_csharp_name(std::string_view t) {
	if (t.empty()) return false;
	for (char c : t)
		if (c == '.' || c == '(' || c == ')' || c == ' ' || c == '\t' || c == '\n' || c == '\r') return false;
	return true;
}
bool bare_csharp_method(std::string_view label, std::string_view sf) {
	if (suffix_lower(sf) != ".cs") return false;
	if (label.size() < 2 || label.substr(label.size() - 2) != "()") return false;
	std::string_view body = label.substr(0, label.size() - 2);
	size_t dot = body.rfind('.');
	if (dot == std::string_view::npos) return false;
	std::string_view owner = body.substr(0, dot), name = body.substr(dot + 1);
	if (!plain_csharp_name(name)) return false;
	if (!owner.empty() && !plain_csharp_name(owner)) return false;
	return true;
}
} // namespace

bool is_file_node(const Graph& g, NodeIndex n) {
	const Node& d = g.node(n);
	const std::string& label = d.label;
	if (label.empty()) return false;
	if (!d.source_file.empty() && is_file_node_label(label, d.source_file)) return true;
	bool parens = label.size() >= 2 && label.compare(label.size() - 2, 2, "()") == 0;
	if (label[0] == '.' && parens) return true;
	if (bare_csharp_method(label, d.source_file)) return true;
	if (parens && g.degree(n) <= 1) return true;
	return false;
}

bool is_concept_node(const Graph& g, NodeIndex n) {
	const std::string& source = g.node(n).source_file;
	if (source.empty()) return true;
	size_t slash = source.rfind('/');
	std::string_view last = slash == std::string::npos ? std::string_view(source) : std::string_view(source).substr(slash + 1);
	return last.find('.') == std::string_view::npos;
}

bool is_ast_tier(const Node& node) {
	if (const std::string* o = extra_of(node.extra, "_origin")) return *o == "\"ast\"";
	const std::string& loc = node.source_location;
	return loc.size() >= 2 && loc[0] == 'L' && loc[1] >= '0' && loc[1] <= '9';
}

bool is_contains_only_ast_node(const Graph& g, NodeIndex n) {
	if (!is_ast_tier(g.node(n))) return false;
	if (g.degree(n) != 1) return false;
	return g.edges()[g.adjacent(n)[0].second].relation == rel::Contains;
}

bool is_json_key_node(const Graph& g, NodeIndex n) {
	static const char* k_noise[] = { "start", "end", "name", "id", "type", "properties", "value", "key", "data",
		"items", "title", "description", "version", "dependencies", "devdependencies", "peerdependencies",
		"optionaldependencies", "bundleddependencies", "bundledependencies" };
	const Node& d = g.node(n);
	std::string src = py_lower(d.source_file);
	if (src.size() < 5 || src.compare(src.size() - 5, 5, ".json") != 0) return false;
	std::string label = d.label;
	size_t a = label.find_first_not_of(" \t\r\n"), b = label.find_last_not_of(" \t\r\n");
	label = a == std::string::npos ? "" : py_lower(label.substr(a, b - a + 1));
	for (const char* k : k_noise)
		if (label == k) return true;
	return false;
}

const std::string* extra_of(const std::vector<std::pair<std::string, std::string>>& extra, std::string_view key) {
	for (const auto& [k, v] : extra)
		if (k == key) return &v;
	return nullptr;
}

std::string extra_string(const std::vector<std::pair<std::string, std::string>>& extra, std::string_view key) {
	const std::string* raw = extra_of(extra, key);
	if (!raw || raw->size() < 2 || (*raw)[0] != '"') return {};
	// unescape the common JSON escapes
	std::string out;
	for (size_t i = 1; i + 1 < raw->size(); ++i) {
		char c = (*raw)[i];
		if (c != '\\') { out += c; continue; }
		char e = (*raw)[++i];
		switch (e) {
		case 'n': out += '\n'; break;
		case 't': out += '\t'; break;
		case 'r': out += '\r'; break;
		case 'b': out += '\b'; break;
		case 'f': out += '\f'; break;
		case 'u': {
			uint32_t cp = static_cast<uint32_t>(std::strtoul(raw->substr(i + 1, 4).c_str(), nullptr, 16));
			i += 4;
			if (cp >= 0xd800 && cp < 0xdc00 && i + 6 < raw->size() && (*raw)[i + 1] == '\\' && (*raw)[i + 2] == 'u') {
				uint32_t lo = static_cast<uint32_t>(std::strtoul(raw->substr(i + 3, 4).c_str(), nullptr, 16));
				cp = 0x10000 + ((cp - 0xd800) << 10) + (lo - 0xdc00);
				i += 6;
			}
			encode(out, cp);
			break;
		}
		default: out += e;
		}
	}
	return out;
}

void set_extra(std::vector<std::pair<std::string, std::string>>& extra, std::string key, std::string raw) {
	for (auto& [k, v] : extra)
		if (k == key) { v = std::move(raw); return; }
	extra.emplace_back(std::move(key), std::move(raw));
}

std::string community_name(const Node& node) { return extra_string(node.extra, "community_name"); }

std::vector<uint32_t> nx_edge_order(const Graph& g) {
	std::vector<uint32_t> out;
	out.reserve(g.edge_count());
	std::vector<char> seen(g.node_count(), 0);
	for (NodeIndex n = 0; n < g.node_count(); ++n) {
		for (const auto& [nb, e] : g.adjacent(n))
			if (!seen[nb]) out.push_back(e);
		seen[n] = 1;
	}
	return out;
}

} // namespace ed::graph::detail
