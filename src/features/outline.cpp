#include "features/outline.hpp"
#include "workspace/explorer.hpp"

#include "app/editor_app.hpp"
#include "app/layout.hpp"
#include "core/files.hpp"
#include "editor/document_manager.hpp"
#include "editor/languages.hpp"
#include "lsp/location_panel.hpp"
#include "lsp/lsp_manager.hpp"
#include "workspace/workspace.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <initializer_list>
#include <memory>

namespace ed {

// ===========================================================================
//  Parsing (port of outline.odin / goto_def.odin: line heuristics, no parser)
// ===========================================================================

namespace {

enum class Lang { None, Odin, C, Rust, Go, Python, Js, Java, Zig };

Lang lang_of(std::string_view name) {
	if (name == "Odin") return Lang::Odin;
	if (name == "C" || name == "C++" || name == "GLSL") return Lang::C;
	if (name == "Rust") return Lang::Rust;
	if (name == "Go") return Lang::Go;
	if (name == "Python") return Lang::Python;
	if (name == "JavaScript" || name == "TypeScript") return Lang::Js;
	if (name == "Java" || name == "C#") return Lang::Java;
	if (name == "Zig") return Lang::Zig;
	return Lang::None;
}

bool is_word(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }

bool starts(std::string_view s, std::string_view prefix) { return s.substr(0, prefix.size()) == prefix; }

int indent_of(std::string_view line) {
	size_t i = 0;
	while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
	return static_cast<int>(i);
}

std::string_view trim(std::string_view s) {
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
	return s;
}

// the first identifier at or after `offset`
std::string_view ident_at(std::string_view s, size_t offset = 0) {
	size_t i = offset;
	while (i < s.size() && !is_word(s[i])) ++i;
	size_t j = i;
	while (j < s.size() && is_word(s[j])) ++j;
	return s.substr(i, j - i);
}

// the last identifier of s (a C function name before its '(')
std::string_view last_ident(std::string_view s) {
	size_t end = s.size();
	while (end > 0 && !is_word(s[end - 1])) --end;
	size_t start = end;
	while (start > 0 && is_word(s[start - 1])) --start;
	return s.substr(start, end - start);
}

// the text between the first pair of quotes (or angle brackets)
std::string_view quoted(std::string_view s) {
	const size_t open = s.find_first_of("\"'<`");
	if (open == std::string_view::npos) return {};
	const char close_char = s[open] == '<' ? '>' : s[open];
	const size_t close = s.find(close_char, open + 1);
	if (close == std::string_view::npos) return {};
	return s.substr(open + 1, close - open - 1);
}

std::string_view strip_prefixes(std::string_view s, std::initializer_list<std::string_view> prefixes) {
	for (bool again = true; again;) {
		again = false;
		for (std::string_view p : prefixes) {
			if (starts(s, p)) {
				s.remove_prefix(p.size());
				again = true;
			}
		}
	}
	return s;
}

bool is_control_word(std::string_view w) {
	static constexpr std::array<std::string_view, 12> words = { "if", "for", "while", "switch", "return", "sizeof",
		"alignof", "else", "do", "case", "catch", "new" };
	return std::find(words.begin(), words.end(), w) != words.end();
}

// Builds the symbol list line by line; tracks the type block whose members follow.
class Parser {
public:
	Parser(std::string_view text, Lang lang) : text_(text), lang_(lang) {}

	std::vector<Symbol> run() {
		size_t start = 0;
		int line = 0;
		while (start <= text_.size()) {
			size_t end = text_.find('\n', start);
			if (end == std::string_view::npos) end = text_.size();
			std::string_view s = text_.substr(start, end - start);
			if (!s.empty() && s.back() == '\r') s.remove_suffix(1);
			if (!s.empty()) parse_line(s, line);
			start = end + 1;
			++line;
		}
		return std::move(out_);
	}

private:
	void add(std::string_view name, SymbolKind kind, int line, std::string_view detail = {}, int depth = 0) {
		if (name.empty()) return;
		out_.push_back({ std::string(name), std::string(trim(detail)), kind, line, depth });
	}

	// a top-level type whose body opens on this line: its members follow until '}' at column 0
	void open_block(std::string_view s, bool is_enum) {
		if (s.find('{') != std::string_view::npos && s.find('}') == std::string_view::npos) {
			in_block_ = true;
			block_enum_ = is_enum;
			block_owner_ = static_cast<int>(out_.size()) - 1;
		}
	}

	bool skip_comment(std::string_view t) {
		if (in_comment_) {
			if (t.find("*/") != std::string_view::npos) in_comment_ = false;
			return true;
		}
		if (starts(t, "/*")) {
			in_comment_ = t.find("*/", 2) == std::string_view::npos;
			return true;
		}
		return starts(t, "//");
	}

	void member(std::string_view t, int line) {
		if (t.empty() || starts(t, "//") || starts(t, "#") || t == "{") return;
		if (block_enum_) {
			const std::string_view name = ident_at(t);
			if (!name.empty() && is_word(t.front())) add(name, SymbolKind::Const, line, "", 1);
			return;
		}
		switch (lang_) {
		case Lang::Odin: { // name: type,
			const size_t colon = t.find(':');
			if (colon == std::string_view::npos || !is_word(t.front())) return;
			std::string_view type = t.substr(colon + 1);
			if (const size_t comma = type.rfind(','); comma != std::string_view::npos) type = type.substr(0, comma);
			if (const size_t c = type.find("//"); c != std::string_view::npos) type = type.substr(0, c);
			for (size_t i = 0, j; i < colon; i = j + 1) { // "a, b: int"
				j = t.find(',', i);
				if (j == std::string_view::npos || j > colon) j = colon;
				add(ident_at(t.substr(i, j - i)), SymbolKind::Field, line, type, 1);
			}
			break;
		}
		case Lang::Rust: { // pub name: Type,
			t = strip_prefixes(t, { "pub(crate) ", "pub " });
			const size_t colon = t.find(':');
			if (colon == std::string_view::npos || !is_word(t.front())) return;
			std::string_view type = t.substr(colon + 1);
			if (const size_t comma = type.rfind(','); comma != std::string_view::npos) type = type.substr(0, comma);
			add(ident_at(t.substr(0, colon)), SymbolKind::Field, line, type, 1);
			break;
		}
		case Lang::Go: { // Name Type
			if (!is_word(t.front())) return;
			const std::string_view name = ident_at(t);
			add(name, SymbolKind::Field, line, t.substr(name.size()), 1);
			break;
		}
		case Lang::C: { // type name; / type name(args);
			if (t.find(':') != std::string_view::npos && t.find("::") == std::string_view::npos && t.back() == ':') return; // public:
			const size_t paren = t.find('(');
			if (paren != std::string_view::npos) {
				const std::string_view name = last_ident(t.substr(0, paren));
				if (!name.empty() && !is_control_word(name)) add(name, SymbolKind::Func, line, "method", 1);
				return;
			}
			const size_t semi = t.find(';');
			if (semi == std::string_view::npos) return;
			std::string_view decl = t.substr(0, semi);
			if (const size_t b = decl.find_first_of("[=:"); b != std::string_view::npos) decl = decl.substr(0, b);
			const std::string_view name = last_ident(decl);
			if (name.empty()) return;
			add(name, SymbolKind::Field, line, decl.substr(0, decl.rfind(name)), 1);
			break;
		}
		default: break;
		}
	}

	void parse_line(std::string_view s, int line) {
		const int indent = indent_of(s);
		const std::string_view t = trim(s);
		if (t.empty()) return;

		if (in_block_) {
			if (indent == 0 && t.front() == '}') {
				in_block_ = false;
				// typedef struct { ... } Name;
				if (block_owner_ >= 0 && out_[static_cast<size_t>(block_owner_)].name == "(anonymous)") {
					const std::string_view name = ident_at(t, 1);
					if (!name.empty()) out_[static_cast<size_t>(block_owner_)].name = std::string(name);
				}
				return;
			}
			if (lang_ != Lang::Python) {
				member(t, line);
				return;
			}
		}

		switch (lang_) {
		case Lang::Odin: odin(s, t, indent, line); break;
		case Lang::C: c_like(s, t, indent, line); break;
		case Lang::Rust: rust(t, indent, line); break;
		case Lang::Go: go(s, t, indent, line); break;
		case Lang::Python: python(t, indent, line); break;
		case Lang::Js: js(t, indent, line); break;
		case Lang::Java: java(t, indent, line); break;
		case Lang::Zig: zig(t, indent, line); break;
		case Lang::None:
			if (indent == 0 && is_word(t.front()) && !starts(t, "//")) add(ident_at(t), SymbolKind::Var, line);
			break;
		}
	}

	void odin(std::string_view s, std::string_view t, int indent, int line) {
		if (skip_comment(t) || indent != 0) return;
		if (starts(t, "package ")) return add(ident_at(t, 8), SymbolKind::Package, line, "package");
		if (starts(t, "import ")) return add(quoted(t), SymbolKind::Import, line, "import");
		if (starts(t, "foreign import ")) return add(quoted(t), SymbolKind::Import, line, "foreign");
		if (!is_word(s.front())) return;
		const std::string_view name = ident_at(s);
		size_t i = name.size();
		while (i < s.size() && s[i] == ' ') ++i;
		if (i >= s.size() || s[i] != ':') return;
		if (i + 1 < s.size() && s[i + 1] == ':') {
			std::string_view rest = trim(s.substr(i + 2));
			if (starts(rest, "#force_inline ")) rest.remove_prefix(14);
			if (starts(rest, "proc")) {
				std::string_view signature = rest.substr(4);
				if (const size_t brace = signature.find('{'); brace != std::string_view::npos) signature = signature.substr(0, brace);
				add(name, SymbolKind::Func, line, signature.size() > 48 ? "proc" : trim(signature));
			} else if (starts(rest, "struct")) {
				add(name, SymbolKind::Type, line, "struct");
				open_block(rest, false);
			} else if (starts(rest, "enum")) {
				add(name, SymbolKind::Type, line, "enum");
				open_block(rest, true);
			} else if (starts(rest, "union")) {
				add(name, SymbolKind::Type, line, "union");
				open_block(rest, false);
			} else if (starts(rest, "bit_set") || starts(rest, "distinct") || starts(rest, "map") || starts(rest, "[")) {
				add(name, SymbolKind::Type, line, "type");
			} else {
				add(name, SymbolKind::Const, line, rest.size() > 32 ? "" : rest);
			}
		} else {
			std::string_view type = trim(s.substr(i + 1));
			if (const size_t eq = type.find('='); eq != std::string_view::npos) type = trim(type.substr(0, eq));
			add(name, SymbolKind::Var, line, type);
		}
	}

	void c_like(std::string_view s, std::string_view t, int indent, int line) {
		if (skip_comment(t)) return;
		if (starts(t, "#include")) return add(quoted(t), SymbolKind::Import, line, "include");
		if (starts(t, "#define ")) return add(ident_at(t, 8), SymbolKind::Const, line, "define");
		if (indent != 0 || t.front() == '#' || t.front() == '}' || t.front() == '{') return;
		std::string_view u = strip_prefixes(t, { "typedef ", "static ", "inline ", "extern ", "constexpr ", "template<", "export " });
		if (starts(t, "template")) return;
		for (const auto& [prefix, is_enum] : { std::pair{ std::string_view("struct "), false }, { "class ", false },
				 { "union ", false }, { "enum class ", true }, { "enum ", true } }) {
			if (!starts(u, prefix)) continue;
			std::string_view name = ident_at(u, prefix.size());
			if (u.substr(prefix.size()).starts_with("{")) name = {};
			// "struct X;" forward declarations and "struct X x = ..." are not definitions
			if (t.find(';') != std::string_view::npos && t.find('{') == std::string_view::npos) {
				if (starts(t, "typedef ")) add(last_ident(t.substr(0, t.find(';'))), SymbolKind::Type, line, "typedef");
				return;
			}
			add(name.empty() ? std::string_view("(anonymous)") : name, SymbolKind::Type, line, trim(prefix));
			open_block(t, is_enum);
			return;
		}
		if (starts(t, "typedef ")) {
			const size_t semi = t.find(';');
			if (semi != std::string_view::npos) add(last_ident(t.substr(0, t.find('(') < semi ? t.find('(') : semi)), SymbolKind::Type, line, "typedef");
			return;
		}
		if (starts(t, "namespace ") || starts(t, "using ")) return;
		if (!is_word(s.front()) && s.front() != '*') return;
		// a function: "type name(" with no '=' before the parenthesis
		const size_t paren = t.find('(');
		const size_t eq = t.find('=');
		if (paren != std::string_view::npos && paren > 0 && (eq == std::string_view::npos || eq > paren)) {
			const std::string_view name = last_ident(t.substr(0, paren));
			if (!name.empty() && !is_control_word(name) && t.find(';') == std::string_view::npos) add(name, SymbolKind::Func, line, "func");
			return;
		}
		// a global: "type name = ...;" or "type name;"
		const size_t semi = t.find(';');
		if (semi != std::string_view::npos) {
			std::string_view decl = t.substr(0, std::min(semi, eq));
			if (const size_t b = decl.find('['); b != std::string_view::npos) decl = decl.substr(0, b);
			const bool constant = starts(t, "const ") || starts(t, "static const") || starts(t, "constexpr");
			add(last_ident(decl), constant ? SymbolKind::Const : SymbolKind::Var, line, "");
		}
	}

	void rust(std::string_view t, int indent, int line) {
		if (skip_comment(t)) return;
		if (starts(t, "use ")) return add(trim(t.substr(4, t.find(';') - 4)), SymbolKind::Import, line, "use");
		if (indent != 0) {
			const std::string_view u = strip_prefixes(t, { "pub(crate) ", "pub ", "async ", "unsafe ", "const " });
			if (starts(u, "fn ") && impl_open_) add(ident_at(u, 3), SymbolKind::Func, line, "method", 1);
			return;
		}
		impl_open_ = false;
		const std::string_view u = strip_prefixes(t, { "pub(crate) ", "pub(super) ", "pub ", "async ", "unsafe ", "extern \"C\" " });
		if (starts(u, "fn ")) return add(ident_at(u, 3), SymbolKind::Func, line, "fn");
		if (starts(u, "struct ")) {
			add(ident_at(u, 7), SymbolKind::Type, line, "struct");
			return open_block(u, false);
		}
		if (starts(u, "enum ")) {
			add(ident_at(u, 5), SymbolKind::Type, line, "enum");
			return open_block(u, true);
		}
		if (starts(u, "trait ")) return add(ident_at(u, 6), SymbolKind::Type, line, "trait");
		if (starts(u, "impl")) {
			std::string_view rest = u.substr(4);
			if (starts(rest, "<")) rest = rest.substr(rest.find('>') + 1);
			if (const size_t f = rest.find(" for "); f != std::string_view::npos) rest = rest.substr(f + 5);
			add(ident_at(rest), SymbolKind::Type, line, "impl");
			impl_open_ = u.find('{') != std::string_view::npos && u.find('}') == std::string_view::npos;
			return;
		}
		if (starts(u, "type ")) return add(ident_at(u, 5), SymbolKind::Type, line, "type");
		if (starts(u, "const ")) return add(ident_at(u, 6), SymbolKind::Const, line, "const");
		if (starts(u, "static ")) return add(ident_at(u, 7), SymbolKind::Var, line, "static");
		if (starts(u, "mod ")) return add(ident_at(u, 4), SymbolKind::Package, line, "mod");
	}

	void go(std::string_view s, std::string_view t, int indent, int line) {
		if (skip_comment(t)) return;
		if (in_imports_) {
			if (t.front() == ')') in_imports_ = false;
			else add(quoted(t), SymbolKind::Import, line, "import");
			return;
		}
		if (indent != 0) return;
		(void)s;
		if (starts(t, "package ")) return add(ident_at(t, 8), SymbolKind::Package, line, "package");
		if (starts(t, "import (")) {
			in_imports_ = true;
			return;
		}
		if (starts(t, "import ")) return add(quoted(t), SymbolKind::Import, line, "import");
		if (starts(t, "func ")) {
			std::string_view rest = t.substr(5);
			if (starts(rest, "(")) {
				const size_t close = rest.find(')');
				if (close == std::string_view::npos) return;
				return add(ident_at(rest, close + 1), SymbolKind::Func, line, "method");
			}
			return add(ident_at(rest), SymbolKind::Func, line, "func");
		}
		if (starts(t, "type ")) {
			const std::string_view name = ident_at(t, 5);
			const bool is_struct = t.find(" struct") != std::string_view::npos;
			add(name, SymbolKind::Type, line, is_struct ? "struct" : t.find(" interface") != std::string_view::npos ? "interface" : "type");
			if (is_struct) open_block(t, false);
			return;
		}
		if (starts(t, "var ")) return add(ident_at(t, 4), SymbolKind::Var, line, "var");
		if (starts(t, "const ")) return add(ident_at(t, 6), SymbolKind::Const, line, "const");
	}

	void python(std::string_view t, int indent, int line) {
		if (t.front() == '#') return;
		if (indent == 0) class_open_ = false;
		const std::string_view u = strip_prefixes(t, { "async " });
		if (starts(u, "def ")) {
			const bool method = indent > 0 && class_open_;
			if (indent > 0 && !method) return;
			return add(ident_at(u, 4), SymbolKind::Func, line, method ? "method" : "def", method ? 1 : 0);
		}
		if (indent != 0) return;
		if (starts(t, "class ")) {
			class_open_ = true;
			return add(ident_at(t, 6), SymbolKind::Type, line, "class");
		}
		if (starts(t, "import ")) return add(trim(t.substr(7)), SymbolKind::Import, line, "import");
		if (starts(t, "from ")) {
			const size_t import = t.find(" import");
			return add(trim(t.substr(5, import == std::string_view::npos ? std::string_view::npos : import - 5)), SymbolKind::Import, line, "from");
		}
		const size_t eq = t.find('=');
		if (eq != std::string_view::npos && eq > 0 && is_word(t.front()) && t[eq + 1] != '=') {
			const std::string_view name = ident_at(t);
			const bool upper = std::all_of(name.begin(), name.end(), [](char c) { return !std::islower(static_cast<unsigned char>(c)); });
			add(name, upper ? SymbolKind::Const : SymbolKind::Var, line, "");
		}
	}

	void js(std::string_view t, int indent, int line) {
		if (skip_comment(t)) return;
		std::string_view u = strip_prefixes(t, { "export ", "default ", "declare " });
		if (starts(t, "import ")) return add(quoted(t.substr(t.rfind(" from ") == std::string_view::npos ? 0 : t.rfind(" from "))), SymbolKind::Import, line, "import");
		if (indent > 0) {
			if (!class_open_) return;
			u = strip_prefixes(u, { "public ", "private ", "protected ", "static ", "async ", "get ", "set ", "readonly " });
			const size_t paren = u.find('(');
			if (paren != std::string_view::npos && paren > 0 && is_word(u.front())) {
				const std::string_view name = ident_at(u);
				if (name.size() == paren && !is_control_word(name)) add(name, SymbolKind::Func, line, "method", 1);
			}
			return;
		}
		class_open_ = false;
		u = strip_prefixes(u, { "async " });
		if (starts(u, "function")) return add(ident_at(u, 8), SymbolKind::Func, line, "function");
		if (starts(u, "class ")) {
			class_open_ = u.find('{') != std::string_view::npos && u.find('}') == std::string_view::npos;
			return add(ident_at(u, 6), SymbolKind::Type, line, "class");
		}
		if (starts(u, "abstract class ")) {
			class_open_ = true;
			return add(ident_at(u, 15), SymbolKind::Type, line, "class");
		}
		if (starts(u, "interface ")) return add(ident_at(u, 10), SymbolKind::Type, line, "interface");
		if (starts(u, "type ")) return add(ident_at(u, 5), SymbolKind::Type, line, "type");
		if (starts(u, "enum ")) {
			add(ident_at(u, 5), SymbolKind::Type, line, "enum");
			return open_block(u, true);
		}
		for (std::string_view kw : { "const ", "let ", "var " }) {
			if (!starts(u, kw)) continue;
			const bool fn = u.find("=>") != std::string_view::npos || u.find("function") != std::string_view::npos;
			return add(ident_at(u, kw.size()), fn ? SymbolKind::Func : kw == "const " ? SymbolKind::Const : SymbolKind::Var, line, fn ? "function" : "");
		}
	}

	void java(std::string_view t, int indent, int line) {
		if (skip_comment(t) || t.front() == '@') return;
		if (starts(t, "import ") || starts(t, "using ")) return add(trim(t.substr(t.find(' ') + 1, t.find(';') - t.find(' ') - 1)), SymbolKind::Import, line, "import");
		if (starts(t, "package ") || starts(t, "namespace ")) return add(trim(t.substr(t.find(' ') + 1, t.find_first_of(";{") - t.find(' ') - 1)), SymbolKind::Package, line, "package");
		const std::string_view u = strip_prefixes(t, { "public ", "private ", "protected ", "internal ", "static ", "final ",
			"abstract ", "sealed ", "synchronized ", "native ", "override ", "virtual ", "async ", "partial ", "readonly " });
		for (std::string_view kw : { "class ", "interface ", "enum ", "record ", "struct " }) {
			if (starts(u, kw)) return add(ident_at(u, kw.size()), SymbolKind::Type, line, trim(kw));
		}
		if (indent > 8) return;
		const size_t paren = u.find('(');
		const size_t eq = u.find('=');
		if (paren != std::string_view::npos && paren > 0 && (eq == std::string_view::npos || eq > paren) && u.find(';') == std::string_view::npos) {
			const std::string_view name = last_ident(u.substr(0, paren));
			if (!name.empty() && !is_control_word(name) && u.substr(0, paren).find(' ') != std::string_view::npos) add(name, SymbolKind::Func, line, "method", indent > 0 ? 1 : 0);
		}
	}

	void zig(std::string_view t, int indent, int line) {
		if (starts(t, "//")) return;
		const std::string_view u = strip_prefixes(t, { "pub ", "export ", "inline ", "extern " });
		if (starts(u, "fn ")) return add(ident_at(u, 3), SymbolKind::Func, line, "fn", indent > 0 ? 1 : 0);
		if (indent != 0) return;
		if (starts(u, "const ") || starts(u, "var ")) {
			const std::string_view name = ident_at(u, u.find(' ') + 1);
			if (u.find("@import(") != std::string_view::npos) return add(quoted(u.substr(u.find("@import("))), SymbolKind::Import, line, "import");
			for (std::string_view kw : { "struct", "enum", "union", "opaque" }) {
				if (u.find(std::string("= ") + std::string(kw)) != std::string_view::npos ||
					u.find(std::string("= packed ") + std::string(kw)) != std::string_view::npos ||
					u.find(std::string("= extern ") + std::string(kw)) != std::string_view::npos)
					return add(name, SymbolKind::Type, line, kw);
			}
			add(name, starts(u, "const ") ? SymbolKind::Const : SymbolKind::Var, line, "");
		}
	}

	std::string_view text_;
	Lang lang_;
	std::vector<Symbol> out_;
	bool in_block_ = false, block_enum_ = false, in_comment_ = false;
	bool in_imports_ = false, impl_open_ = false, class_open_ = false;
	int block_owner_ = -1;
};

// the name a line defines at the top level, for go to definition
bool defines(const Symbol& s, std::string_view word) {
	return s.name == word && s.kind != SymbolKind::Import && s.kind != SymbolKind::Package;
}

std::string_view word_at(std::string_view line, int column) {
	size_t c = static_cast<size_t>(std::clamp(column, 0, static_cast<int>(line.size())));
	if (c == line.size() || !is_word(line[c])) {
		if (c > 0 && is_word(line[c - 1])) --c;
		else return {};
	}
	size_t start = c, end = c;
	while (start > 0 && is_word(line[start - 1])) --start;
	while (end < line.size() && is_word(line[end])) ++end;
	return line.substr(start, end - start);
}

std::string ext_of(const std::string& path) {
	const size_t dot = path.rfind('.');
	const size_t slash = path.rfind('/');
	return dot == std::string::npos || (slash != std::string::npos && dot < slash) ? std::string() : path.substr(dot);
}

// colors per kind (DESIGN.md: cyan types, emerald procedures, violet constants)
void kind_color(SymbolKind kind, float& r, float& g, float& b, float& a) {
	a = 1.0f;
	switch (kind) {
	case SymbolKind::Type: r = 0.49f; g = 0.83f; b = 0.99f; break;
	case SymbolKind::Func: r = 0.31f; g = 0.90f; b = 0.67f; break;
	case SymbolKind::Const: r = 0.74f; g = 0.76f; b = 1.00f; break;
	case SymbolKind::Import:
	case SymbolKind::Package: r = 0.53f; g = 0.57f; b = 0.60f; break;
	default: r = g = b = a = 0.0f; // the theme's text color
	}
	if (a > 0.0f && !Rtheme_is_dark()) { // the same hues, dark enough to read on a light background
		switch (kind) {
		case SymbolKind::Type: r = 0.00f; g = 0.40f; b = 0.66f; break;
		case SymbolKind::Func: r = 0.05f; g = 0.45f; b = 0.29f; break;
		case SymbolKind::Const: r = 0.33f; g = 0.30f; b = 0.75f; break;
		default: r = 0.38f; g = 0.41f; b = 0.44f; break;
		}
	}
}

const char* group_title(SymbolKind kind) {
	switch (kind) {
	case SymbolKind::Package:
	case SymbolKind::Import: return "Imports";
	case SymbolKind::Type: return "Types";
	case SymbolKind::Func: return "Procedures";
	case SymbolKind::Const: return "Enums & Constants";
	default: return "Variables";
	}
}

int group_of(SymbolKind kind) {
	switch (kind) {
	case SymbolKind::Package:
	case SymbolKind::Import: return 0;
	case SymbolKind::Type: return 1;
	case SymbolKind::Func: return 2;
	case SymbolKind::Const: return 3;
	default: return 4;
	}
}

} // namespace

std::vector<Symbol> Outline::parse(std::string_view text, std::string_view language) {
	return Parser(text, lang_of(language)).run();
}

// ===========================================================================
//  Panel
// ===========================================================================

void Outline::refresh() {
	Document* doc = app_.docs().current();
	const int generation = ++generation_;
	if (!doc) {
		apply({}, R_INVALID_ID, "");
		return;
	}
	const std::string language = doc->language();
	const std::string label = doc->untitled() ? doc->name() : doc->path().stem().string();
	const Rid editor = doc->editor();
	if (doc->line_count() <= 20000) {
		apply(parse(doc->text(), language), editor, label);
		return;
	}
	// a large file: parse a copy on a worker; a newer refresh drops this result
	auto text = std::make_shared<std::string>(doc->text());
	run_async([this, text, language, editor, label, generation] {
		auto symbols = std::make_shared<std::vector<Symbol>>(parse(*text, language));
		post_ui([this, symbols, editor, label, generation] {
			if (generation == generation_) apply(std::move(*symbols), editor, label);
		});
	});
}

void Outline::apply(std::vector<Symbol> symbols, Rid editor, const std::string& file_label) {
	symbols_ = std::move(symbols);
	editor_ = editor;
	top_lines_.clear();
	top_index_.clear();
	for (int i = 0; i < static_cast<int>(symbols_.size()); ++i) {
		const Symbol& s = symbols_[static_cast<size_t>(i)];
		if (s.depth == 0 && (s.kind == SymbolKind::Func || s.kind == SymbolKind::Type)) {
			top_lines_.push_back(s.line);
			top_index_.push_back(i);
		}
	}
	set_text(count_, std::format("{} SYM", symbols_.size()));
	set_text(mini_file_, file_label);
	rebuild_views();
}

std::string Outline::symbol_at_line(int line) const {
	const Document* doc = app_.docs().current();
	if (!doc || doc->editor() != editor_ || top_lines_.empty()) return {};
	const auto it = std::upper_bound(top_lines_.begin(), top_lines_.end(), line);
	if (it == top_lines_.begin()) return {};
	const Symbol& s = symbols_[static_cast<size_t>(top_index_[static_cast<size_t>(it - top_lines_.begin() - 1)])];
	return s.kind == SymbolKind::Func ? s.name + "()" : s.name;
}

bool Outline::passes_filter(const Symbol& s) const {
	switch (kind_) {
	case KindFilter::Types: if (s.kind != SymbolKind::Type && !(s.depth == 1 && s.kind == SymbolKind::Field)) return false; break;
	case KindFilter::Funcs: if (s.kind != SymbolKind::Func) return false; break;
	case KindFilter::Consts: if (s.kind != SymbolKind::Const) return false; break;
	case KindFilter::All: break;
	}
	std::string_view query = filter_text_;
	if (!query.empty() && query.front() == ':') {
		// ":struct", ":proc", ":enum"... matches the detail or the group; the rest of the text is the name
		const size_t space = query.find(' ');
		const std::string_view kind = query.substr(1, space == std::string_view::npos ? std::string_view::npos : space - 1);
		const std::string_view group = group_title(s.kind);
		auto has = [](std::string_view hay, std::string_view needle) {
			return std::search(hay.begin(), hay.end(), needle.begin(), needle.end(),
				[](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); }) != hay.end();
		};
		const bool alias = (kind == "proc" || kind == "func" || kind == "fn") ? s.kind == SymbolKind::Func
			: (kind == "type" || kind == "struct" || kind == "class") ? (s.kind == SymbolKind::Type && (kind == "type" || has(s.detail, kind)))
			: (kind == "const" || kind == "enum") ? (s.kind == SymbolKind::Const || has(s.detail, kind))
			: (kind == "field") ? s.kind == SymbolKind::Field
			: (kind == "import") ? s.kind == SymbolKind::Import
			: has(s.detail, kind) || has(group, kind);
		if (!alias) return false;
		query = space == std::string_view::npos ? std::string_view() : query.substr(space + 1);
	}
	if (query.empty()) return true;
	return std::search(s.name.begin(), s.name.end(), query.begin(), query.end(),
		[](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); }) != s.name.end();
}

void Outline::rebuild_views() {
	moving_ = true;
	Rtree_view_clear_items(tree_);
	std::array<Rid, 5> groups;
	groups.fill(R_INVALID_ID);
	std::array<int, 5> counts{};
	const bool filtering = !filter_text_.empty() || kind_ != KindFilter::All;
	Rid owner_item = R_INVALID_ID; // the last top-level type: its members go under it
	bool owner_passed = false;
	for (Symbol& s : symbols_) {
		const bool pass = passes_filter(s);
		if (s.depth == 0) {
			owner_item = R_INVALID_ID;
			owner_passed = pass;
		}
		// a member shows when it or its type matches
		if (!pass && !(s.depth == 1 && owner_passed && !filtering)) {
			if (!(s.depth == 1 && pass)) continue;
		}
		const int g = s.depth == 1 && owner_item != R_INVALID_ID ? -1 : group_of(s.kind);
		Rid parent = owner_item;
		if (g >= 0) {
			if (groups[static_cast<size_t>(g)] == R_INVALID_ID) {
				groups[static_cast<size_t>(g)] = Rtree_view_add_item(tree_, R_INVALID_ID, group_title(s.kind));
				Rtree_item_set_expanded(groups[static_cast<size_t>(g)], R_TRUE);
			}
			parent = groups[static_cast<size_t>(g)];
			counts[static_cast<size_t>(g)]++;
		}
		const std::string text = s.depth == 1 ? (s.detail.empty() ? s.name : std::format("{}    {}", s.name, s.detail))
			: (s.kind == SymbolKind::Type ? std::format("{} :: {}    Ln {}", s.name, s.detail, s.line + 1)
			: std::format("{}    Ln {}", s.name, s.line + 1));
		const Rid item = Rtree_view_add_item(tree_, parent, text.c_str());
		Rtree_item_set_user_handle(item, &s);
		float r, gr, b, a;
		kind_color(s.kind, r, gr, b, a);
		if (a > 0.0f) Rtree_item_set_text_color(item, r, gr, b, a);
		if (s.depth == 0 && s.kind == SymbolKind::Type) {
			owner_item = item;
			Rtree_item_set_expanded(item, filtering ? R_TRUE : R_FALSE);
		}
	}
	// "Procedures  5"
	for (size_t g = 0; g < groups.size(); ++g) {
		if (groups[g] == R_INVALID_ID) continue;
		const std::string title = std::format("{}    {}", Rtree_item_get_text(groups[g]), counts[g]);
		Rtree_item_set_text(groups[g], title.c_str());
	}
	moving_ = false;
	rebuild_mini();
}

void Outline::rebuild_mini() {
	moving_ = true;
	Rtree_view_clear_items(mini_);
	// hidden by the user: left empty (its rows would point at symbols gone since), filled when it shows again
	if (!app_.explorer().section_live(sidebar::kOutline)) {
		moving_ = false;
		return;
	}
	size_t listed = 0;
	for (Symbol& s : symbols_) {
		if (s.depth != 0 || s.kind == SymbolKind::Import || s.kind == SymbolKind::Package || s.kind == SymbolKind::Var) continue;
		const char badge = s.kind == SymbolKind::Type ? 'S' : s.kind == SymbolKind::Func ? 'P' : 'E';
		const std::string text = std::format("{}  {}    {}", badge, s.name, s.line + 1);
		const Rid item = Rtree_view_add_item(mini_, R_INVALID_ID, text.c_str());
		Rtree_item_set_user_handle(item, &s);
		++listed;
		float r, g, b, a;
		kind_color(s.kind, r, g, b, a);
		if (a > 0.0f) Rtree_item_set_text_color(item, r, g, b, a);
	}
	// nothing to list: said, not left blank (a row without a symbol: a click on it does nothing)
	if (listed == 0) {
		const Document* doc = app_.docs().current();
		Rtree_view_add_item(mini_, R_INVALID_ID, doc ? "No symbols in this file" : "Open a file to see its symbols");
	}
	moving_ = false;
}

void Outline::set_kind_filter(KindFilter filter) {
	kind_ = filter;
	set_class(app_.widget("outline.k.all"), "active", filter == KindFilter::All);
	set_class(app_.widget("outline.k.types"), "active", filter == KindFilter::Types);
	set_class(app_.widget("outline.k.funcs"), "active", filter == KindFilter::Funcs);
	set_class(app_.widget("outline.k.consts"), "active", filter == KindFilter::Consts);
	rebuild_views();
}

void Outline::move_to(const Symbol& symbol, bool focus) {
	Document* doc = app_.docs().current();
	if (!doc || doc->editor() != editor_) return;
	if (focus) jump_push();
	// the name on its line, selected
	const std::string_view line = doc->line(symbol.line);
	const size_t at = line.find(symbol.name);
	if (at != std::string_view::npos) doc->select({ symbol.line, static_cast<int>(at) }, { symbol.line, static_cast<int>(at + symbol.name.size()) });
	else doc->set_cursor({ symbol.line, 0 });
	doc->scroll_to_line(symbol.line);
	if (focus) doc->focus();
}

void Outline::on_selected(Rid, Rid item, void* user_data) {
	auto* self = static_cast<Outline*>(user_data);
	if (self->moving_ || item == R_INVALID_ID) return;
	if (const auto* s = static_cast<const Symbol*>(Rtree_item_get_user_handle(item))) self->move_to(*s, false);
}

void Outline::on_activated(Rid, Rid item, void* user_data) {
	auto* self = static_cast<Outline*>(user_data);
	if (const auto* s = static_cast<const Symbol*>(Rtree_item_get_user_handle(item))) {
		const Symbol to = *s; // closing the modal rebuilds the lists
		self->app_.explorer().close_section(sidebar::kOutline);
		self->move_to(to, true);
	}
}

void Outline::on_filter_changed(Rid, const char* text, void* user_data) {
	auto* self = static_cast<Outline*>(user_data);
	self->filter_text_ = text ? text : "";
	self->filter_timer_.start(0.08, false, [self] { self->rebuild_views(); });
}

// ===========================================================================
//  Go to definition (goto_def.odin): the current file first, then the workspace
// ===========================================================================

void Outline::goto_definition() {
	Document* doc = app_.docs().current();
	if (!doc) return;
	if (app_.lsp().goto_definition()) return; // the language server answers; else the heuristic below
	guess_definition();
}

void Outline::guess_definition() {
	Document* doc = app_.docs().current();
	if (!doc) return;
	const TextPos pos = doc->cursor();
	const std::string word(word_at(doc->line(pos.line), pos.column));
	if (word.empty()) {
		app_.status("No symbol under the cursor.");
		return;
	}
	// the current file: instant
	std::vector<Definition> local;
	const std::vector<Symbol> symbols = parse(doc->text(), doc->language());
	// on the definition itself: where it is used instead
	for (const Symbol& s : symbols) {
		if (defines(s, word) && s.line == pos.line) {
			find_references();
			return;
		}
	}
	for (const Symbol& s : symbols) {
		if (defines(s, word) && s.line != pos.line) {
			const std::string_view l = doc->line(s.line);
			const size_t at = l.find(word);
			local.push_back({ doc->path(), s.line, at == std::string_view::npos ? 0 : static_cast<int>(at), std::string(trim(l)) });
		}
	}
	if (local.size() == 1) {
		open_definition(local.front());
		return;
	}
	Workspace& ws = app_.workspace();
	if (!ws.has_folder()) {
		show_definitions(word, std::move(local));
		return;
	}
	// the workspace, on a worker: files with the same extension (C: .c and .h)
	std::string ext = doc->untitled() ? std::string() : doc->path().extension().string();
	std::vector<std::string> exts{ ext };
	if (ext == ".c" || ext == ".h" || ext == ".cpp" || ext == ".hpp" || ext == ".cc") exts = { ".c", ".h", ".cpp", ".hpp", ".cc", ".hh" };
	if (ext == ".ts" || ext == ".js" || ext == ".tsx" || ext == ".jsx") exts = { ".ts", ".js", ".tsx", ".jsx" };
	std::vector<std::string> paths;
	for (const IndexEntry* e : ws.files()) {
		if (ext.empty() || std::find(exts.begin(), exts.end(), ext_of(e->path)) != exts.end()) paths.push_back(e->path);
	}
	const WorkspaceRoots roots = ws.roots();
	const fs::path current = doc->path();
	const std::string language = doc->language();
	const int generation = ++definition_generation_;
	app_.status("Looking for {}...", word);
	run_async([this, word, paths = std::move(paths), roots, current, language, generation, local = std::move(local)]() mutable {
		constexpr size_t kMaxResults = 50;
		auto results = std::make_shared<std::vector<Definition>>(std::move(local));
		std::string text;
		for (const std::string& relative : paths) {
			if (results->size() >= kMaxResults) break;
			const fs::path path = roots.absolute(relative);
			if (!current.empty() && files::same_path(path, current)) continue;
			if (!files::read(path, text) || text.size() > 8u * 1024u * 1024u) continue;
			// cheap reject before parsing
			if (text.find(word) == std::string::npos) continue;
			const char* lang = Rlanguage_for_file(relative.c_str());
			for (const Symbol& s : parse(text, lang ? lang : language)) {
				if (!defines(s, word)) continue;
				size_t start = 0;
				for (int l = 0; l < s.line && start != std::string::npos; ++l) start = text.find('\n', start) + 1;
				std::string_view line_text = std::string_view(text).substr(start, text.find('\n', start) - start);
				const size_t at = line_text.find(word);
				results->push_back({ path, s.line, at == std::string_view::npos ? 0 : static_cast<int>(at), std::string(trim(line_text)) });
			}
		}
		post_ui([this, word, results, generation] {
			if (generation == definition_generation_) show_definitions(word, std::move(*results));
		});
	});
}

Outline::Outline(EditorApp& app) : Module(app) {}
Outline::~Outline() = default;

void Outline::find_references() {
	Document* doc = app_.docs().current();
	if (!doc) return;
	if (app_.lsp().references()) return; // the server answers in its own panel
	const TextPos pos = doc->cursor();
	const std::string word(word_at(doc->line(pos.line), pos.column));
	if (word.empty()) {
		app_.status("No symbol under the cursor.");
		return;
	}
	// open documents are searched as they are in the editor (unsaved edits),
	// the rest of the workspace from disk on a worker
	struct Source {
		fs::path path;
		std::string text; // empty: read from disk
	};
	auto sources = std::make_shared<std::vector<Source>>();
	for (const auto& open : app_.docs().all()) {
		if (!open->untitled()) sources->push_back({ open->path(), std::string(open->text()) });
	}
	if (doc->untitled()) sources->push_back({ fs::path(), std::string(doc->text()) });
	Workspace& ws = app_.workspace();
	if (ws.has_folder()) {
		std::string ext = doc->untitled() ? std::string() : doc->path().extension().string();
		std::vector<std::string> exts{ ext };
		if (ext == ".c" || ext == ".h" || ext == ".cpp" || ext == ".hpp" || ext == ".cc" || ext == ".hh") exts = { ".c", ".h", ".cpp", ".hpp", ".cc", ".hh" };
		if (ext == ".ts" || ext == ".js" || ext == ".tsx" || ext == ".jsx") exts = { ".ts", ".js", ".tsx", ".jsx" };
		for (const IndexEntry* e : ws.files()) {
			if (!ext.empty() && std::find(exts.begin(), exts.end(), ext_of(e->path)) == exts.end()) continue;
			const fs::path path = ws.absolute(e->path);
			if (app_.docs().find_path(path)) continue; // already in the list, with its edits
			sources->push_back({ path, {} });
		}
	}
	const int generation = ++references_generation_;
	app_.status("Finding references to {}...", word);
	run_async([this, word, sources, generation] {
		constexpr size_t kMaxResults = 5000;
		auto rows = std::make_shared<std::vector<lsp::Location>>();
		std::string disk;
		for (const Source& source : *sources) {
			if (rows->size() >= kMaxResults) break;
			const std::string* text = &source.text;
			if (source.text.empty()) {
				if (!files::read(source.path, disk) || disk.size() > 8u * 1024u * 1024u) continue;
				text = &disk;
			}
			const std::string_view all(*text);
			size_t at = all.find(word);
			if (at == std::string_view::npos) continue; // most files: one scan, nothing else
			int line = 0;
			size_t line_start = 0, counted = 0;
			while (at != std::string_view::npos && rows->size() < kMaxResults) {
				const size_t end = at + word.size();
				const bool whole = (at == 0 || !is_word(all[at - 1])) && (end >= all.size() || !is_word(all[end]));
				if (whole) {
					for (; counted < at; ++counted) {
						if (all[counted] == '\n') {
							++line;
							line_start = counted + 1;
						}
					}
					size_t line_end = all.find('\n', line_start);
					if (line_end == std::string_view::npos) line_end = all.size();
					lsp::Location row;
					row.path = source.path;
					row.line = line;
					row.column = static_cast<int>(at - line_start);
					row.length = static_cast<int>(word.size());
					row.text = std::string(trim(all.substr(line_start, line_end - line_start)));
					rows->push_back(std::move(row));
				}
				at = all.find(word, end);
			}
		}
		post_ui([this, word, rows, generation] {
			if (generation != references_generation_) return;
			const size_t count = rows->size();
			app_.lsp().peek("References", word, std::move(*rows));
			app_.status("{} reference{} to {}{}", count, count == 1 ? "" : "s", word, count >= 5000 ? " (first 5000)" : "");
		});
	});
}

void Outline::open_definition(const Definition& d) {
	if (d.path.empty()) {
		// an untitled document: the current one
		if (Document* doc = app_.docs().current()) {
			jump_push();
			doc->set_cursor({ d.line, d.column });
			doc->scroll_to_line(d.line);
		}
		return;
	}
	app_.docs().open_at(d.path, { d.line, d.column });
}

void Outline::show_definitions(const std::string& word, std::vector<Definition> results) {
	if (results.empty()) {
		app_.status("No definition found for {}.", word);
		return;
	}
	if (results.size() == 1) {
		app_.status("");
		open_definition(results.front());
		return;
	}
	// several (overloads, implementations in other files): the peek sheet, as the references
	const size_t count = results.size();
	std::vector<lsp::Location> places;
	places.reserve(count);
	for (Definition& d : results) {
		lsp::Location l;
		l.path = std::move(d.path);
		l.line = d.line;
		l.column = d.column;
		l.length = static_cast<int>(word.size());
		l.text = std::move(d.preview);
		places.push_back(std::move(l));
	}
	app_.lsp().peek("Definitions", word, std::move(places));
	app_.status("{} definitions of {}.", count, word);
}

// ===========================================================================
//  Jump list (Nav_History of goto_def.odin): Mod+[ back, Mod+] forward
// ===========================================================================

bool Outline::current_jump(Jump& out) const {
	const Document* doc = app_.docs().current();
	if (!doc || doc->untitled()) return false;
	out = { doc->path(), doc->cursor() };
	return true;
}

void Outline::jump_push() {
	constexpr size_t kMax = 100;
	if (jumping_) return;
	Jump here;
	if (!current_jump(here)) return;
	if (!back_.empty() && files::same_path(back_.back().path, here.path) && back_.back().pos.line == here.pos.line) return;
	back_.push_back(std::move(here));
	if (back_.size() > kMax) back_.erase(back_.begin());
	forward_.clear();
}

bool Outline::jump_to(const Jump& jump) {
	jumping_ = true;
	Document* doc = app_.docs().open(jump.path);
	jumping_ = false;
	if (!doc) return false;
	doc->set_cursor(jump.pos);
	doc->scroll_to_line(jump.pos.line);
	doc->focus();
	return true;
}

void Outline::jump_back() {
	while (!back_.empty()) {
		Jump target = back_.back();
		back_.pop_back();
		Jump here;
		if (current_jump(here)) forward_.push_back(here);
		if (jump_to(target)) return;
	}
	app_.status("No earlier location.");
}

void Outline::jump_forward() {
	while (!forward_.empty()) {
		Jump target = forward_.back();
		forward_.pop_back();
		Jump here;
		if (current_jump(here)) back_.push_back(here);
		if (jump_to(target)) return;
	}
	app_.status("No later location.");
}

// ===========================================================================

void Outline::init() {
	register_languages();
	tree_ = app_.widget("outline");
	mini_ = app_.widget("outline.mini");
	// no ground of its own: the sidebar's material (or its modal's) shows behind the rows
	Rwidget_set_color(mini_, R_COLOR_INPUT, 0.0f, 0.0f, 0.0f, 0.0f);
	Rwidget_set_color(mini_, R_COLOR_BORDER, 0.0f, 0.0f, 0.0f, 0.0f);
	Rwidget_set_metric(mini_, R_METRIC_BORDER_WIDTH, 0.0f);
	filter_ = app_.widget("outline.filter");
	count_ = app_.widget("outline.count");
	mini_file_ = app_.widget("outline.mini.file");
	for (Rid tree : { tree_, mini_ }) {
		Rtree_view_set_selection_changed_callback(tree, &Outline::on_selected, this);
		Rtree_view_set_activated_callback(tree, &Outline::on_activated, this);
	}
	Rtext_input_set_changed_callback(filter_, &Outline::on_filter_changed, this);

	auto& c = app_.commands();
	c.add("outline.kind_all", "Outline: All Symbols", "", [this] { set_kind_filter(KindFilter::All); });
	c.add("outline.kind_types", "Outline: Types", "", [this] { set_kind_filter(KindFilter::Types); });
	c.add("outline.kind_funcs", "Outline: Procedures", "", [this] { set_kind_filter(KindFilter::Funcs); });
	c.add("outline.kind_consts", "Outline: Enums & Constants", "", [this] { set_kind_filter(KindFilter::Consts); });
	// the symbols of the file in the modal (filter, Enter jumps), no side panel needed
	c.add("outline.focus", "Go to Symbol in File", "Mod+Shift+O", [this] {
		Document* doc = app_.docs().current();
		if (!doc) return;
		std::vector<lsp::Location> rows;
		for (const Symbol& s : parse(doc->text(), doc->language())) {
			lsp::Location row;
			row.path = doc->path();
			row.line = s.line;
			const std::string_view l = doc->line(s.line);
			const size_t at = l.find(s.name);
			row.column = at == std::string_view::npos ? 0 : static_cast<int>(at);
			row.length = static_cast<int>(s.name.size());
			row.text = std::string(s.depth > 0 ? "    " : "") + s.name + (s.detail.empty() ? "" : "  ·  " + s.detail);
			rows.push_back(std::move(row));
		}
		if (rows.empty()) {
			app_.status("No symbols in {}.", doc->name());
			return;
		}
		app_.lsp().peek("Symbols", doc->name(), std::move(rows));
	});
	c.add("outline.goto_definition", "Go to Definition", "F12", [this] { goto_definition(); });
	c.add("outline.references", "Find References", "Shift+F12", [this] { find_references(); });
	c.add("outline.back", "Navigate Back", "Mod+[", [this] { jump_back(); });
	c.add("outline.forward", "Navigate Forward", "Mod+]", [this] { jump_forward(); });
}

} // namespace ed
