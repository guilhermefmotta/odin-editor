// graphify's node ids (graphify/ids.py): make_id(*parts) joins the parts with '_' after stripping
// stray '_' / '.' from each, then normalize_id(): casefold, runs of non-word characters become one
// '_', repeated '_' collapse, leading / trailing '_' go.
//
// Differences from Python (documented, deliberate): casefold covers ASCII, Latin-1, Latin
// Extended-A, Greek and Cyrillic capitals (the letters identifiers use); NFKC recomposition is not
// run. Every other non-ASCII character is kept as a word character, as Python's \w keeps letters.
#include "graph/extract.hpp"

#include <algorithm>
#include <cstring>

namespace ed::graph {
namespace {

// UTF-8 decode one code point at s[i]; returns its length (1 on a bad byte)
size_t decode(std::string_view s, size_t i, uint32_t& cp) {
	unsigned char c = static_cast<unsigned char>(s[i]);
	if (c < 0x80) { cp = c; return 1; }
	int n = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
	if (n == 1 || i + n > s.size()) { cp = c; return 1; }
	cp = c & (0x7F >> n);
	for (int k = 1; k < n; ++k) cp = (cp << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3F);
	return static_cast<size_t>(n);
}

void encode(uint32_t cp, std::string& out) {
	if (cp < 0x80) out += static_cast<char>(cp);
	else if (cp < 0x800) { out += static_cast<char>(0xC0 | (cp >> 6)); out += static_cast<char>(0x80 | (cp & 0x3F)); }
	else if (cp < 0x10000) {
		out += static_cast<char>(0xE0 | (cp >> 12)); out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
		out += static_cast<char>(0x80 | (cp & 0x3F));
	} else {
		out += static_cast<char>(0xF0 | (cp >> 18)); out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
		out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F)); out += static_cast<char>(0x80 | (cp & 0x3F));
	}
}

uint32_t fold(uint32_t cp) {
	if (cp >= 'A' && cp <= 'Z') return cp + 32;
	if (cp < 0x80) return cp;
	if ((cp >= 0xC0 && cp <= 0xDE && cp != 0xD7)) return cp + 32;
	if (cp == 0xDF) return cp; // ß (Python folds to "ss": handled by the caller)
	if (cp >= 0x100 && cp <= 0x17F && cp != 0x130 && cp != 0x131 && cp != 0x138 && cp != 0x149 && cp != 0x17F) {
		bool odd_upper = (cp >= 0x139 && cp <= 0x148) || (cp >= 0x179 && cp <= 0x17E);
		if (odd_upper) return (cp % 2 == 1) ? cp + 1 : cp;
		return (cp % 2 == 0) ? cp + 1 : cp;
	}
	if (cp >= 0x391 && cp <= 0x3AB && cp != 0x3A2) return cp + 32; // Greek
	if (cp >= 0x410 && cp <= 0x42F) return cp + 32;               // Cyrillic
	if (cp >= 0x400 && cp <= 0x40F) return cp + 80;
	return cp;
}

bool is_word(uint32_t cp) {
	if (cp < 0x80) return (cp >= '0' && cp <= '9') || (cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z') || cp == '_';
	// Latin-1 punctuation and symbols are not word characters; letters are
	if (cp < 0xC0) return cp == 0xAA || cp == 0xB5 || cp == 0xBA || cp == 0xB2 || cp == 0xB3 || cp == 0xB9;
	if (cp == 0xD7 || cp == 0xF7) return false;
	if (cp >= 0x2000 && cp <= 0x206F) return false; // general punctuation
	if (cp >= 0x3000 && cp <= 0x303F) return false; // CJK punctuation
	if (cp >= 0xFF00 && cp <= 0xFF0F) return false;
	return true;
}

} // namespace

std::string normalize_id(std::string_view s) {
	std::string out;
	out.reserve(s.size());
	bool pending_sep = false;
	for (size_t i = 0; i < s.size();) {
		uint32_t cp = 0;
		i += decode(s, i, cp);
		if (cp == 0xDF) { // ß casefolds to "ss"
			if (pending_sep && !out.empty()) out += '_';
			pending_sep = false;
			out += "ss";
			continue;
		}
		cp = fold(cp);
		if (!is_word(cp) || cp == '_') {
			pending_sep = true;
			continue;
		}
		if (pending_sep && !out.empty()) out += '_';
		pending_sep = false;
		encode(cp, out);
	}
	return out;
}

std::string make_id(std::initializer_list<std::string_view> parts) {
	std::string joined;
	bool first = true;
	for (std::string_view p : parts) {
		if (p.empty()) continue;
		size_t b = 0, e = p.size();
		while (b < e && (p[b] == '_' || p[b] == '.')) ++b;
		while (e > b && (p[e - 1] == '_' || p[e - 1] == '.')) --e;
		if (!first) joined += '_';
		first = false;
		joined.append(p.substr(b, e - b));
	}
	return normalize_id(joined);
}

std::string file_stem(std::string_view rel) {
	size_t slash = rel.rfind('/');
	size_t dot = rel.rfind('.');
	if (dot == std::string_view::npos || (slash != std::string_view::npos && dot < slash) ||
		dot == (slash == std::string_view::npos ? 0 : slash + 1))
		return std::string(rel);
	return std::string(rel.substr(0, dot));
}

std::string loc(int line) { return "L" + std::to_string(line); }

// SHA-1 (FIPS 180-1), for the ids graphify salts with hashlib.sha1 (C# namespaces)
std::string sha1_hex(std::string_view data) {
	uint32_t h[5] = { 0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0 };
	std::string msg(data);
	uint64_t bits = static_cast<uint64_t>(msg.size()) * 8;
	msg += static_cast<char>(0x80);
	while (msg.size() % 64 != 56) msg += '\0';
	for (int i = 7; i >= 0; --i) msg += static_cast<char>((bits >> (i * 8)) & 0xFF);
	auto rol = [](uint32_t v, int n) { return (v << n) | (v >> (32 - n)); };
	for (size_t off = 0; off < msg.size(); off += 64) {
		uint32_t w[80];
		for (int i = 0; i < 16; ++i)
			w[i] = (uint32_t(uint8_t(msg[off + i * 4])) << 24) | (uint32_t(uint8_t(msg[off + i * 4 + 1])) << 16) |
				(uint32_t(uint8_t(msg[off + i * 4 + 2])) << 8) | uint32_t(uint8_t(msg[off + i * 4 + 3]));
		for (int i = 16; i < 80; ++i) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
		uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
		for (int i = 0; i < 80; ++i) {
			uint32_t f, k;
			if (i < 20) f = (b & c) | (~b & d), k = 0x5A827999;
			else if (i < 40) f = b ^ c ^ d, k = 0x6ED9EBA1;
			else if (i < 60) f = (b & c) | (b & d) | (c & d), k = 0x8F1BBCDC;
			else f = b ^ c ^ d, k = 0xCA62C1D6;
			uint32_t t = rol(a, 5) + f + e + k + w[i];
			e = d, d = c, c = rol(b, 30), b = a, a = t;
		}
		h[0] += a, h[1] += b, h[2] += c, h[3] += d, h[4] += e;
	}
	static const char* hex = "0123456789abcdef";
	std::string out;
	for (uint32_t v : h)
		for (int i = 28; i >= 0; i -= 4) out += hex[(v >> i) & 0xF];
	return out;
}

namespace {
std::string lower_ext(std::string_view path) {
	size_t slash = path.rfind('/');
	std::string_view name = slash == std::string_view::npos ? path : path.substr(slash + 1);
	size_t dot = name.rfind('.');
	if (dot == std::string_view::npos || dot == 0) return {};
	std::string ext(name.substr(dot));
	std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	return ext;
}
} // namespace

std::string language_of(std::string_view path) {
	std::string ext = lower_ext(path);
	if (ext == ".py" || ext == ".pyi") return "python";
	if (ext == ".js" || ext == ".jsx" || ext == ".mjs" || ext == ".cjs") return "javascript";
	if (ext == ".ts" || ext == ".mts" || ext == ".cts") return "typescript";
	if (ext == ".tsx") return "tsx";
	if (ext == ".go") return "go";
	if (ext == ".rs") return "rust";
	if (ext == ".c") return "c";
	if (ext == ".h") return "c"; // a C++ header (class, namespace, template...) is re-routed to the
	                            // C++ grammar by its text in extract (graphify's _is_cpp_header)
	if (ext == ".cpp" || ext == ".cc" || ext == ".cxx" || ext == ".hpp" || ext == ".hh" || ext == ".hxx" ||
		ext == ".cu" || ext == ".cuh" || ext == ".ino" || ext == ".ipp" || ext == ".tpp")
		return "cpp";
	if (ext == ".java") return "java";
	if (ext == ".cs") return "csharp";
	if (ext == ".rb" || ext == ".rake") return "ruby";
	if (ext == ".php") return "php";
	if (ext == ".sh" || ext == ".bash" || ext == ".zsh") return "bash";
	if (ext == ".kt" || ext == ".kts") return "kotlin";
	return {};
}

Lang lang_from_name(std::string_view n) {
	if (n == "python") return Lang::Python;
	if (n == "javascript") return Lang::JavaScript;
	if (n == "typescript") return Lang::TypeScript;
	if (n == "tsx") return Lang::Tsx;
	if (n == "go") return Lang::Go;
	if (n == "rust") return Lang::Rust;
	if (n == "c") return Lang::C;
	if (n == "cpp") return Lang::Cpp;
	if (n == "java") return Lang::Java;
	if (n == "csharp") return Lang::CSharp;
	if (n == "ruby") return Lang::Ruby;
	if (n == "php") return Lang::Php;
	if (n == "bash") return Lang::Bash;
	if (n == "kotlin") return Lang::Kotlin;
	if (n == "markdown") return Lang::Markdown;
	return Lang::None;
}

const char* lang_name(Lang l) {
	switch (l) {
	case Lang::Python: return "python";
	case Lang::JavaScript: return "javascript";
	case Lang::TypeScript: return "typescript";
	case Lang::Tsx: return "tsx";
	case Lang::Go: return "go";
	case Lang::Rust: return "rust";
	case Lang::C: return "c";
	case Lang::Cpp: return "cpp";
	case Lang::Java: return "java";
	case Lang::CSharp: return "csharp";
	case Lang::Ruby: return "ruby";
	case Lang::Php: return "php";
	case Lang::Bash: return "bash";
	case Lang::Kotlin: return "kotlin";
	case Lang::Markdown: return "markdown";
	default: return "";
	}
}

bool is_test_path(std::string_view rel) {
	size_t slash = rel.rfind('/');
	std::string name(slash == std::string_view::npos ? rel : rel.substr(slash + 1));
	std::string lower = name;
	std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	std::string stem = file_stem(lower);
	if (stem.rfind("test_", 0) == 0 || (stem.size() > 5 && stem.compare(stem.size() - 5, 5, "_test") == 0)) return true;
	if (stem.find(".test") != std::string::npos || stem.find(".spec") != std::string::npos) return true;
	if (stem.size() > 4 && stem.compare(stem.size() - 4, 4, "test") == 0 && name.size() > 4 &&
		std::isupper(static_cast<unsigned char>(name[file_stem(name).size() - 4])))
		return true; // FooTest.java, FooTests.cs
	if (stem.size() > 5 && stem.compare(stem.size() - 5, 5, "tests") == 0 && std::isupper(static_cast<unsigned char>(name[file_stem(name).size() - 5])))
		return true;
	if (stem.size() > 5 && stem.compare(stem.size() - 5, 5, "_spec") == 0) return true;
	std::string dir = "/" + std::string(slash == std::string_view::npos ? std::string_view{} : rel.substr(0, slash)) + "/";
	return dir.find("/__tests__/") != std::string::npos;
}

} // namespace ed::graph
