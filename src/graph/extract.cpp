// The per-file half of graphify's AST extraction (graphify/extract.py, extractors/engine.py's
// _extract_generic, extractors/go.py, rust.py, bash.py), on tree-sitter, in C++.
//
// One generic walker driven by graphify's LanguageConfig table (lang_config below: the same class /
// function / import / call node types, the same name and body fields), plus the hooks graphify
// keeps per language (C/C++ declarators, Go receivers and package-scoped types, Rust impl blocks,
// Bash's script entry, Ruby's qualified modules, Python docstrings). It produces graphify's nodes
// (same ids, labels, source_location) and the edges the file alone proves (contains, method,
// inherits / implements / references to a type of the same file, calls inside the file,
// rationale_for, defines); everything that needs another file becomes a fact for resolve.cpp.
//
// Intended differences from graphify (it is ~60k lines of special cases; this port keeps the rules
// that shape the graph and drops the long tail):
// - no per-call-site metadata (`also_seen`, `_callable`, `metadata.type_path`, scope chains...);
// - C#'s namespace node id is make_id("csharp_namespace", ns), not a salted hash;
// - no indirect_call (callbacks, method values) and no dynamic imports;
// - Python docstring / comment labels are not run through graphify's secret redaction;
// - Odin additions: every node carries kind / language / line / end_line, test functions get
//   kind "test", and resolve.cpp adds `tests` edges (INFERRED) from tests to what they test.
#include "graph/extract.hpp"

#include <tree_sitter/api.h>

#include <algorithm>
#include <cstring>
#include <functional>
#include <unordered_set>

extern "C" {
const TSLanguage* tree_sitter_python();
const TSLanguage* tree_sitter_javascript();
const TSLanguage* tree_sitter_typescript();
const TSLanguage* tree_sitter_tsx();
const TSLanguage* tree_sitter_go();
const TSLanguage* tree_sitter_rust();
const TSLanguage* tree_sitter_c();
const TSLanguage* tree_sitter_cpp();
const TSLanguage* tree_sitter_java();
const TSLanguage* tree_sitter_c_sharp();
const TSLanguage* tree_sitter_ruby();
const TSLanguage* tree_sitter_php();
const TSLanguage* tree_sitter_bash();
const TSLanguage* tree_sitter_kotlin();
}

namespace ed::graph {

const TSLanguage* ts_language(Lang l) {
	switch (l) {
	case Lang::Python: return tree_sitter_python();
	case Lang::JavaScript: return tree_sitter_javascript();
	case Lang::TypeScript: return tree_sitter_typescript();
	case Lang::Tsx: return tree_sitter_tsx();
	case Lang::Go: return tree_sitter_go();
	case Lang::Rust: return tree_sitter_rust();
	case Lang::C: return tree_sitter_c();
	case Lang::Cpp: return tree_sitter_cpp();
	case Lang::Java: return tree_sitter_java();
	case Lang::CSharp: return tree_sitter_c_sharp();
	case Lang::Ruby: return tree_sitter_ruby();
	case Lang::Php: return tree_sitter_php();
	case Lang::Bash: return tree_sitter_bash();
	case Lang::Kotlin: return tree_sitter_kotlin();
	default: return nullptr;
	}
}

namespace {

std::vector<LangConfig> make_configs() {
	std::vector<LangConfig> all(16);
	auto& py = all[static_cast<int>(Lang::Python)];
	py.lang = Lang::Python;
	py.class_types = { "class_definition" };
	py.function_types = { "function_definition" };
	py.import_types = { "import_statement", "import_from_statement" };
	py.call_types = { "call" };
	py.call_accessor_types = { "attribute" };
	py.call_accessor_field = "attribute";
	py.call_object_field = "object";
	py.boundary_types = { "function_definition" };

	auto& js = all[static_cast<int>(Lang::JavaScript)];
	js.lang = Lang::JavaScript;
	js.class_types = { "class_declaration" };
	js.function_types = { "function_declaration", "generator_function_declaration", "method_definition" };
	js.import_types = { "import_statement", "export_statement" };
	js.call_types = { "call_expression", "new_expression", "jsx_opening_element", "jsx_self_closing_element" };
	js.call_accessor_types = { "member_expression" };
	js.call_accessor_field = "property";
	js.call_object_field = "object";
	js.boundary_types = { "function_declaration", "generator_function_declaration", "arrow_function",
		"method_definition", "function_expression", "generator_function" };

	auto& ts = all[static_cast<int>(Lang::TypeScript)];
	ts = js;
	ts.lang = Lang::TypeScript;
	ts.class_types = { "class_declaration", "abstract_class_declaration", "interface_declaration",
		"enum_declaration", "type_alias_declaration" };
	ts.function_types = { "function_declaration", "generator_function_declaration", "method_definition",
		"method_signature", "abstract_method_signature" };
	ts.call_types = { "call_expression", "new_expression" };
	auto& tsx = all[static_cast<int>(Lang::Tsx)];
	tsx = ts;
	tsx.lang = Lang::Tsx;
	tsx.call_types.insert("jsx_opening_element");
	tsx.call_types.insert("jsx_self_closing_element");

	auto& java = all[static_cast<int>(Lang::Java)];
	java.lang = Lang::Java;
	java.class_types = { "class_declaration", "interface_declaration", "record_declaration", "enum_declaration",
		"annotation_type_declaration" };
	java.function_types = { "method_declaration", "constructor_declaration" };
	java.import_types = { "import_declaration" };
	java.call_types = { "method_invocation", "object_creation_expression" };
	java.call_function_field = "name";
	java.call_object_field = "object";
	java.boundary_types = { "method_declaration", "constructor_declaration" };

	auto& c = all[static_cast<int>(Lang::C)];
	c.lang = Lang::C;
	c.function_types = { "function_definition" };
	c.import_types = { "preproc_include" };
	c.call_types = { "call_expression" };
	c.call_accessor_types = { "field_expression" };
	c.call_accessor_field = "field";
	c.call_object_field = "argument";
	c.boundary_types = { "function_definition" };

	auto& cpp = all[static_cast<int>(Lang::Cpp)];
	cpp = c;
	cpp.lang = Lang::Cpp;
	cpp.class_types = { "class_specifier", "struct_specifier", "enum_specifier", "union_specifier" };
	cpp.call_accessor_types = { "field_expression", "qualified_identifier" };

	auto& rb = all[static_cast<int>(Lang::Ruby)];
	rb.lang = Lang::Ruby;
	rb.class_types = { "class", "module" };
	rb.function_types = { "method", "singleton_method" };
	rb.call_types = { "call" };
	rb.call_function_field = "method";
	rb.call_object_field = "receiver";
	rb.name_fallback_child_types = { "constant", "scope_resolution", "identifier" };
	rb.body_fallback_child_types = { "body_statement" };
	rb.boundary_types = { "method", "singleton_method" };

	auto& cs = all[static_cast<int>(Lang::CSharp)];
	cs.lang = Lang::CSharp;
	cs.class_types = { "class_declaration", "interface_declaration", "enum_declaration", "struct_declaration",
		"record_declaration", "delegate_declaration" };
	cs.function_types = { "method_declaration", "constructor_declaration" };
	cs.import_types = { "using_directive" };
	cs.call_types = { "invocation_expression", "object_creation_expression" };
	cs.call_accessor_types = { "member_access_expression" };
	cs.call_accessor_field = "name";
	cs.call_object_field = "expression";
	cs.body_fallback_child_types = { "declaration_list" };
	cs.boundary_types = { "method_declaration", "constructor_declaration" };

	auto& kt = all[static_cast<int>(Lang::Kotlin)];
	kt.lang = Lang::Kotlin;
	kt.class_types = { "class_declaration", "object_declaration", "type_alias" };
	kt.function_types = { "function_declaration" };
	kt.import_types = { "import_header", "import" };
	kt.call_types = { "call_expression" };
	kt.call_function_field = "";
	kt.call_accessor_types = { "navigation_expression" };
	kt.call_accessor_field = "";
	kt.name_fallback_child_types = { "type_identifier", "simple_identifier", "identifier" };
	kt.body_fallback_child_types = { "function_body", "class_body", "enum_class_body" };
	kt.boundary_types = { "function_declaration" };

	auto& php = all[static_cast<int>(Lang::Php)];
	php.lang = Lang::Php;
	php.class_types = { "class_declaration", "interface_declaration", "enum_declaration", "trait_declaration" };
	php.function_types = { "function_definition", "method_declaration" };
	php.import_types = { "namespace_use_clause" };
	php.call_types = { "function_call_expression", "member_call_expression", "nullsafe_member_call_expression",
		"scoped_call_expression", "object_creation_expression" };
	php.call_accessor_types = { "member_call_expression" };
	php.call_accessor_field = "name";
	php.call_object_field = "object";
	php.name_fallback_child_types = { "name" };
	php.body_fallback_child_types = { "declaration_list", "compound_statement", "enum_declaration_list" };
	php.boundary_types = { "function_definition", "method_declaration", "anonymous_function", "arrow_function" };

	// the languages graphify extracts with a dedicated module (go.py, rust.py, bash.py) reuse the
	// walker with their own node types
	auto& go = all[static_cast<int>(Lang::Go)];
	go.lang = Lang::Go;
	go.function_types = { "function_declaration", "method_declaration" };
	go.import_types = { "import_declaration" };
	go.call_types = { "call_expression" };
	go.call_accessor_types = { "selector_expression" };
	go.call_accessor_field = "field";
	go.call_object_field = "operand";
	go.boundary_types = { "function_declaration", "method_declaration", "func_literal" };

	auto& rs = all[static_cast<int>(Lang::Rust)];
	rs.lang = Lang::Rust;
	rs.class_types = { "struct_item", "enum_item", "trait_item", "union_item" };
	rs.function_types = { "function_item", "function_signature_item" };
	rs.import_types = { "use_declaration" };
	rs.call_types = { "call_expression", "macro_invocation" };
	rs.call_accessor_types = { "field_expression" };
	rs.call_accessor_field = "field";
	rs.call_object_field = "value";
	rs.boundary_types = { "function_item", "closure_expression" };

	auto& sh = all[static_cast<int>(Lang::Bash)];
	sh.lang = Lang::Bash;
	sh.function_types = { "function_definition" };
	sh.call_types = { "command" };
	sh.call_function_field = "name";
	sh.boundary_types = { "function_definition" };
	return all;
}

} // namespace

const LangConfig& lang_config(Lang l) {
	static const std::vector<LangConfig> configs = make_configs();
	return configs[static_cast<int>(l)];
}

namespace {

bool is_null(TSNode n) { return ts_node_is_null(n); }
std::string_view type_of(TSNode n) { return ts_node_is_null(n) ? std::string_view() : std::string_view(ts_node_type(n)); }
TSNode nth(TSNode n, uint32_t i) { return ts_node_is_null(n) || i >= ts_node_named_child_count(n) ? TSNode{} : ts_node_named_child(n, i); }
TSNode field(TSNode n, const char* name) { if (ts_node_is_null(n)) return TSNode{}; return ts_node_child_by_field_name(n, name, static_cast<uint32_t>(std::strlen(name))); }
int line_of(TSNode n) { return static_cast<int>(ts_node_start_point(n).row) + 1; }
int end_line_of(TSNode n) { return static_cast<int>(ts_node_end_point(n).row) + 1; }

template <typename F>
void each_named(TSNode n, F&& f) {
	if (ts_node_is_null(n)) return;
	uint32_t count = ts_node_named_child_count(n);
	for (uint32_t i = 0; i < count; ++i) f(ts_node_named_child(n, i));
}
TSNode first_named_of(TSNode n, std::initializer_list<std::string_view> types) {
	if (ts_node_is_null(n)) return TSNode{};
	uint32_t count = ts_node_named_child_count(n);
	for (uint32_t i = 0; i < count; ++i) {
		TSNode c = ts_node_named_child(n, i);
		for (auto t : types)
			if (type_of(c) == t) return c;
	}
	return TSNode{};
}

std::string strip_quotes(std::string_view s) {
	while (!s.empty() && (s.front() == '"' || s.front() == '\'' || s.front() == '`' || s.front() == '<')) s.remove_prefix(1);
	while (!s.empty() && (s.back() == '"' || s.back() == '\'' || s.back() == '`' || s.back() == '>')) s.remove_suffix(1);
	return std::string(s);
}

std::string last_segment(std::string_view s) {
	size_t best = std::string_view::npos;
	for (std::string_view sep : { "::", ".", "\\", "/" }) {
		size_t p = s.rfind(sep);
		if (p != std::string_view::npos && (best == std::string_view::npos || p + sep.size() > best)) best = p + sep.size();
	}
	return std::string(best == std::string_view::npos ? s : s.substr(best));
}
std::string qualifier_of(std::string_view s) {
	for (std::string_view sep : { "::", ".", "\\" }) {
		size_t p = s.rfind(sep);
		if (p != std::string_view::npos) return std::string(s.substr(0, p));
	}
	return {};
}

// the number of code points (Python's len) of UTF-8 text
size_t u8len(std::string_view s) {
	size_t n = 0;
	for (unsigned char c : s)
		if ((c & 0xC0) != 0x80) ++n;
	return n;
}

// graphify's _shorten_rationale_label: whitespace collapsed, textwrap.shorten(width=80, "…"), which
// also breaks hyphenated words after their hyphens ("cross-" "community")
std::string shorten_label(std::string_view text, size_t width = 80) {
	std::vector<std::string> words;
	std::string cur;
	for (char ch : text) {
		if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\f' || ch == '\v') {
			if (!cur.empty()) words.push_back(std::move(cur)), cur.clear();
		} else cur += ch;
	}
	if (!cur.empty()) words.push_back(cur);
	std::string flat;
	for (auto& w : words) flat += (flat.empty() ? "" : " ") + w;
	if (u8len(flat) <= width) return flat;
	// chunks: words split after inner hyphens, a " " between words
	std::vector<std::string> chunks;
	for (size_t wi = 0; wi < words.size(); ++wi) {
		if (wi) chunks.push_back(" ");
		const std::string& w = words[wi];
		size_t start = 0;
		for (size_t i = 1; i + 1 < w.size(); ++i) {
			if (w[i] == '-' && std::isalnum(static_cast<unsigned char>(w[i - 1])) && std::isalpha(static_cast<unsigned char>(w[i + 1]))) {
				chunks.push_back(w.substr(start, i + 1 - start));
				start = i + 1;
			}
		}
		chunks.push_back(w.substr(start));
	}
	std::vector<std::string> line;
	size_t len = 0;
	for (auto& c : chunks) {
		if (len + u8len(c) > width) break;
		line.push_back(c);
		len += u8len(c);
	}
	while (!line.empty() && (line.back() == " " || len + 1 > width)) {
		len -= u8len(line.back());
		line.pop_back();
	}
	std::string out;
	for (auto& c : line) out += c;
	if (out.empty()) {
		std::string cut;
		size_t n = 0;
		for (size_t i = 0; i < flat.size() && n < width - 1; ++n) {
			size_t l = 1;
			unsigned char c = static_cast<unsigned char>(flat[i]);
			if (c >= 0xF0) l = 4; else if (c >= 0xE0) l = 3; else if (c >= 0xC0) l = 2;
			cut.append(flat, i, l);
			i += l;
		}
		return cut + "\xE2\x80\xA6";
	}
	return out + "\xE2\x80\xA6";
}

struct Walker {
	std::string_view src;
	Lang lang;
	const LangConfig& cfg;
	FileFacts& f;
	std::unordered_set<std::string> seen;
	std::vector<std::string> ns_stack;   // C# namespaces (part of ids)
	std::vector<std::string> ruby_stack; // Ruby's enclosing modules (labels "Shop::Greeter")
	struct Body { std::string fid, cls; TSNode node; std::string owner_name; TSNode fn; };
	std::vector<Body> bodies;
	std::unordered_map<std::string, std::string> self_names; // function id -> Go receiver name
	std::unordered_set<std::string> edge_keys; // source \x1f target \x1f relation
	std::string dir; // the file's folder (the scan root's name at the root: graphify's Go package ids)
	std::unordered_map<std::string, std::string> nested_parent; // nested function -> the one it is in

	Walker(std::string_view s, Lang l, FileFacts& facts, std::string_view root_name)
		: src(s), lang(l), cfg(lang_config(l)), f(facts) {
		size_t slash = f.rel.rfind('/');
		dir = slash == std::string::npos ? std::string(root_name) : f.rel.substr(0, slash);
	}

	std::string text(TSNode n) const {
		if (is_null(n)) return {};
		uint32_t b = ts_node_start_byte(n), e = ts_node_end_byte(n);
		if (b >= src.size()) return {};
		return std::string(src.substr(b, std::min<size_t>(e, src.size()) - b));
	}

	bool add_node(const std::string& id, const std::string& label, TSNode at, const std::string& kind) {
		if (id.empty() || !seen.insert(id).second) return false;
		Node n;
		n.id = id;
		n.label = label;
		n.source_file = f.rel;
		n.line = is_null(at) ? 1 : line_of(at);
		n.end_line = is_null(at) ? 1 : end_line_of(at);
		n.source_location = loc(n.line);
		n.kind = kind;
		n.language = lang_name(lang);
		f.local.nodes.push_back(std::move(n));
		return true;
	}
	std::vector<std::string> cpp_ns; // enclosing C++ namespaces ("" = anonymous)
	std::string cpp_scope() const {
		std::string out;
		for (auto& n : cpp_ns)
			if (!n.empty()) out += n + "::";
		return out;
	}

	void add_edge(const std::string& s, const std::string& t, const char* relation, int line,
		const char* context = "", const char* confidence = conf::Extracted, double score = 1.0, double weight = 1.0) {
		if (s.empty() || t.empty() || (s == t && (lang != Lang::Python || std::string_view(relation) != "calls"))) return; // graphify keeps Python recursion
		if (!edge_keys.insert(s + '\x1f' + t + '\x1f' + relation).second) return;
		Edge e;
		e.source = s;
		e.target = t;
		e.relation = relation;
		e.confidence = confidence;
		e.confidence_score = score;
		e.source_file = f.rel;
		e.source_location = loc(line);
		e.weight = weight;
		e.context = context;
		f.local.edges.push_back(std::move(e));
	}

	// ---- names ----

	std::string class_name(TSNode n) {
		TSNode name = field(n, "name");
		if (!is_null(name)) return text(name);
		for (auto& t : cfg.name_fallback_child_types) {
			TSNode c = first_named_of(n, { t });
			if (!is_null(c)) return text(c);
		}
		return {};
	}

	// C / C++: the declarator chain down to the name (graphify's _get_c_func_name / _get_cpp_func_name)
	TSNode c_declarator_name(TSNode decl) {
		for (int guard = 0; guard < 16 && !is_null(decl); ++guard) {
			auto t = type_of(decl);
			if (t == "identifier" || t == "field_identifier" || t == "qualified_identifier" || t == "destructor_name" ||
				t == "operator_name" || t == "type_identifier")
				return decl;
			TSNode next = field(decl, "declarator");
			if (is_null(next)) {
				next = first_named_of(decl, { "identifier", "field_identifier", "qualified_identifier", "destructor_name",
					"operator_name", "function_declarator", "pointer_declarator", "reference_declarator" });
			}
			decl = next;
		}
		return TSNode{};
	}

	std::string function_name(TSNode n) {
		if (lang == Lang::C || lang == Lang::Cpp) {
			TSNode name = c_declarator_name(field(n, "declarator"));
			if (is_null(name)) return {};
			if (type_of(name) == "destructor_name") return "~" + text(first_named_of(name, { "identifier" }));
			return text(name);
		}
		if (lang == Lang::Kotlin) return text(first_named_of(n, { "simple_identifier", "identifier" }));
		TSNode name = field(n, "name");
		if (!is_null(name)) return text(name);
		for (auto& t : cfg.name_fallback_child_types) {
			TSNode c = first_named_of(n, { t });
			if (!is_null(c)) return text(c);
		}
		return {};
	}

	TSNode find_body(TSNode n) {
		TSNode b = field(n, "body");
		if (!is_null(b)) return b;
		for (auto& t : cfg.body_fallback_child_types) {
			TSNode c = first_named_of(n, { t });
			if (!is_null(c)) return c;
		}
		return TSNode{};
	}

	std::string kind_of_class(std::string_view t) {
		if (t.find("interface") != std::string_view::npos || t == "trait_item" || t == "trait_declaration") return "interface";
		if (t.find("struct") != std::string_view::npos || t == "record_declaration") return "struct";
		if (t.find("enum") != std::string_view::npos) return "enum";
		if (t == "module") return "module";
		return "class";
	}

	bool has_test_marker(TSNode fn, const std::string& name) {
		bool test_file = is_test_path(f.rel);
		switch (lang) {
		case Lang::Python:
			return name.rfind("test", 0) == 0 && (test_file || name.rfind("test_", 0) == 0);
		case Lang::Go:
			return test_file && (name.rfind("Test", 0) == 0 || name.rfind("Benchmark", 0) == 0 || name.rfind("Fuzz", 0) == 0);
		case Lang::Ruby:
		case Lang::Php:
			return (test_file || f.rel.find("test") != std::string::npos) && name.rfind("test", 0) == 0;
		case Lang::Java:
		case Lang::Kotlin:
		case Lang::CSharp: {
			TSNode mods = first_named_of(fn, { "modifiers", "attribute_list" });
			std::string m = is_null(mods) ? std::string() : text(mods);
			if (lang == Lang::CSharp) {
				TSNode prev = ts_node_prev_named_sibling(fn);
				(void)prev;
				std::string head = text(fn).substr(0, 200);
				return head.find("[Test") != std::string::npos || head.find("[Fact") != std::string::npos ||
					head.find("[Theory") != std::string::npos;
			}
			return m.find("@Test") != std::string::npos || m.find("@ParameterizedTest") != std::string::npos;
		}
		case Lang::Rust: {
			TSNode prev = ts_node_prev_named_sibling(fn);
			return !is_null(prev) && type_of(prev) == "attribute_item" && text(prev).find("test") != std::string::npos;
		}
		case Lang::JavaScript:
		case Lang::TypeScript:
		case Lang::Tsx:
			return test_file && name.rfind("test", 0) == 0;
		default:
			return test_file && name.rfind("test", 0) == 0;
		}
	}

	// ---- the walk (graphify's walk(node, parent_class_nid)) ----

	void walk(TSNode node, const std::string& cls) {
		auto t = type_of(node);
		if (cfg.import_types.count(t)) {
			on_import(node);
			if (!(lang == Lang::JavaScript || lang == Lang::TypeScript || lang == Lang::Tsx) || t != "export_statement") return;
		}
		if (lang == Lang::Go) {
			if (t == "type_spec" || t == "type_alias") { go_type(node); return; }
			if (t == "package_clause") f.package = text(first_named_of(node, { "package_identifier" }));
		}
		if (lang == Lang::Rust && t == "impl_item") { rust_impl(node); return; }
		if (lang == Lang::Rust && t == "mod_item") {
			TSNode body = field(node, "body");
			if (!is_null(body)) each_named(body, [&](TSNode c) { walk(c, cls); });
			return;
		}
		if (lang == Lang::CSharp && (t == "namespace_declaration" || t == "file_scoped_namespace_declaration")) {
			std::string ns = text(field(node, "name"));
			std::string nid = "csharp_namespace:" + sha1_hex(ns).substr(0, 16);
			if (add_node(nid, ns, node, "module")) add_edge(f.file_id, nid, rel::Contains, line_of(node));
			if (f.package.empty()) f.package = ns;
			ns_stack.push_back(ns);
			TSNode body = field(node, "body");
			if (!is_null(body)) each_named(body, [&](TSNode c) { walk(c, cls); });
			else if (t == "file_scoped_namespace_declaration") {
				for (TSNode s = ts_node_next_named_sibling(node); !is_null(s); s = ts_node_next_named_sibling(s)) walk(s, cls);
				ns_stack.pop_back();
				return;
			}
			ns_stack.pop_back();
			return;
		}
		if ((lang == Lang::Java || lang == Lang::Kotlin) && (t == "package_declaration" || t == "package_header")) {
			TSNode id = first_named_of(node, { "scoped_identifier", "identifier" });
			f.package = text(id);
			return;
		}
		if (lang == Lang::Php && t == "namespace_definition") {
			f.package = text(field(node, "name"));
			TSNode body = field(node, "body");
			if (!is_null(body)) each_named(body, [&](TSNode c) { walk(c, cls); });
			return;
		}
		if (lang == Lang::Cpp && t == "namespace_definition") {
			cpp_ns.push_back(text(field(node, "name")));
			each_named(node, [&](TSNode c) { walk(c, cls); });
			cpp_ns.pop_back();
			return;
		}
		if (cfg.class_types.count(t)) { on_class(node, cls); return; }
		if (cfg.function_types.count(t)) { on_function(node, cls); return; }
		if (!cls.empty() && class_field(node, cls)) return;
		if (lang == Lang::Cpp && !cls.empty() && (t == "field_declaration" || t == "declaration")) {
			cpp_member_declaration(node, cls);
			return;
		}
		if ((lang == Lang::JavaScript || lang == Lang::TypeScript || lang == Lang::Tsx) &&
			(t == "lexical_declaration" || t == "variable_declaration") && cls.empty()) {
			js_declarations(node);
			return;
		}
		if (lang == Lang::Python && t == "decorated_definition") {
			TSNode def = field(node, "definition");
			if (!is_null(def)) walk(def, cls);
			return;
		}
		if (lang == Lang::Bash && t == "command") return; // the script's own calls (bash_entry)
		each_named(node, [&](TSNode c) { walk(c, cls); });
	}

	void on_class(TSNode node, const std::string& parent) {
		std::string name = class_name(node);
		if (name.empty()) {
			each_named(node, [&](TSNode c) { walk(c, parent); });
			return;
		}
		auto t = type_of(node);
		std::string label = name;
		std::string nid;
		if (lang == Lang::Ruby) {
			std::string qualified;
			for (auto& s : ruby_stack) qualified += s + "::";
			qualified += name;
			label = qualified;
			nid = make_id({ f.stem, qualified });
			ruby_stack.push_back(name);
		} else if (!parent.empty()) {
			nid = make_id({ parent, name });
		} else {
			std::string ns;
			for (auto& s : ns_stack) ns += (ns.empty() ? "" : ".") + s;
			nid = make_id({ f.stem, ns, name });
		}
		std::string kind = kind_of_class(t);
		if (lang == Lang::Kotlin && t == "class_declaration") {
			for (uint32_t i = 0; i < ts_node_child_count(node); ++i)
				if (type_of(ts_node_child(node, i)) == "interface") kind = "interface";
		}
		if (lang == Lang::Cpp && is_null(field(node, "body"))) {
			// `class X;` at file or namespace scope: graphify's forward-declared class node;
			// `class X` used as a type elsewhere is not a declaration
			TSNode up = ts_node_parent(node);
			if (parent.empty() && !is_null(up) && (type_of(up) == "translation_unit" || type_of(up) == "declaration_list") &&
				(t == "class_specifier" || t == "struct_specifier")) {
				if (add_node(nid, label, node, kind)) {
					add_edge(f.file_id, nid, rel::Contains, line_of(node));
					f.class_kind[nid] = kind;
					f.top_classes.emplace(name, nid);
					f.cpp_forward.insert(nid);
					f.cpp_qualified[nid] = cpp_scope() + name;
				}
			}
			return;
		}
		if (lang == Lang::Cpp) {
			auto q = parent.empty() ? std::string() : f.cpp_qualified.count(parent) ? f.cpp_qualified[parent] + "::" : std::string();
			f.cpp_qualified[nid] = (parent.empty() ? cpp_scope() : q) + name;
		}
		add_node(nid, label, node, kind);
		add_edge(parent.empty() ? f.file_id : parent, nid, rel::Contains, line_of(node));
		f.class_kind[nid] = kind;
		if (parent.empty() || lang == Lang::Ruby) f.top_classes.emplace(name, nid);
		else f.members[parent].emplace(name, nid);
		collect_bases(node, nid);
		TSNode body = find_body(node);
		if (!is_null(body)) {
			each_named(body, [&](TSNode c) {
				if (enum_case(c, nid)) return;
				walk(c, nid);
			});
		}
		if (lang == Lang::Ruby) ruby_stack.pop_back();
	}

	// an enum's members (graphify: `case_of` from the enum, Java #1719 and its parities)
	bool enum_case(TSNode c, const std::string& cls) {
		auto t = type_of(c);
		TSNode name;
		if (t == "enum_constant" || t == "enumerator" || t == "enum_variant" || t == "enum_member_declaration" ||
			t == "enum_case" || t == "enum_assignment")
			name = field(c, "name");
		else if (t == "enum_entry") name = first_named_of(c, { "simple_identifier", "identifier" });
		else if (t == "property_identifier" && type_of(ts_node_parent(c)) == "enum_body") name = c;
		else return false;
		if (is_null(name)) return true;
		std::string n = text(name);
		std::string id = make_id({ cls, n });
		if (add_node(id, n, c, "constant")) add_edge(cls, id, "case_of", line_of(c));
		return true;
	}

	void on_function(TSNode node, const std::string& cls) {
		std::string name = function_name(node);
		if (name.empty()) return;
		auto t = type_of(node);
		std::string owner_name; // C++ `Square::area` defined outside the class
		std::string display = name;
		if (lang == Lang::Cpp && name.find("::") != std::string::npos && cls.empty()) {
			owner_name = last_segment(qualifier_of(name));
			std::string member = last_segment(name);
			display = owner_name + "::" + member;
		}
		std::string nid, label;
		std::string owner = cls;
		if (lang == Lang::Go && t == "method_declaration") {
			// the receiver's type: package-scoped ids (graphify/extractors/go.py)
			TSNode recv = field(node, "receiver");
			std::string type_name, recv_name;
			each_named(recv, [&](TSNode p) {
				if (type_of(p) != "parameter_declaration") return;
				recv_name = text(field(p, "name"));
				TSNode ty = field(p, "type");
				while (!is_null(ty) && (type_of(ty) == "pointer_type" || type_of(ty) == "generic_type")) {
					TSNode inner = first_named_of(ty, { "type_identifier", "generic_type", "qualified_type" });
					if (is_null(inner)) break;
					ty = inner;
				}
				if (!is_null(ty)) type_name = type_of(ty) == "generic_type" ? text(field(ty, "type")) : text(ty);
			});
			if (type_name.empty()) return;
			owner = make_id({ dir, type_name });
			nid = make_id({ owner, name });
			label = "." + name + "()";
			if (!recv_name.empty()) self_names[nid] = recv_name;
		} else if (!owner.empty()) {
			std::string id_name = name;
			if (lang == Lang::Ruby) {
				if (!id_name.empty() && id_name.back() == '!') id_name = id_name.substr(0, id_name.size() - 1) + "_bang";
				else if (!id_name.empty() && id_name.back() == '?') id_name = id_name.substr(0, id_name.size() - 1) + "_pred";
				else if (!id_name.empty() && id_name.back() == '=') id_name = id_name.substr(0, id_name.size() - 1) + "_eq";
			}
			nid = make_id({ owner, id_name });
			label = "." + name + "()";
		} else {
			std::string ns;
			for (auto& s : ns_stack) ns += (ns.empty() ? "" : ".") + s;
			nid = make_id({ f.stem, ns, display });
			label = display + "()";
		}
		std::string kind = owner.empty() && owner_name.empty() ? "function" : "method";
		if (has_test_marker(node, name)) kind = "test";
		if (!add_node(nid, label, node, kind)) return;
		if (lang == Lang::Bash) add_edge(f.file_id, nid, "defines", line_of(node));
		else if (!owner.empty()) add_edge(owner, nid, rel::Method, line_of(node));
		else add_edge(f.file_id, nid, rel::Contains, line_of(node));
		if (!owner.empty()) f.members[owner].emplace(name, nid);
		else if (!owner_name.empty()) f.out_of_class_methods.emplace_back(owner_name, nid, line_of(node));
		else f.top_functions.emplace(name, nid);
		if (lang == Lang::Go && t == "method_declaration") f.out_of_class_methods.emplace_back("", nid, 0); // marker: Go method
		if (lang == Lang::Cpp && !owner_name.empty() && cpp_zero_args(field(node, "declarator")))
			f.zero_args[nid] = cpp_zero_signature(node, field(node, "declarator"));
		collect_signature_types(node, nid);
		TSNode body = find_body(node);
		if (lang == Lang::Cpp || lang == Lang::C) body = field(node, "body");
		if (lang == Lang::Kotlin && is_null(body)) body = first_named_of(node, { "function_body" });
		if (!is_null(body)) bodies.push_back({ nid, owner, body, owner_name, node });
		if (!is_null(body) && (lang == Lang::Python || lang == Lang::JavaScript || lang == Lang::TypeScript || lang == Lang::Tsx))
			nested_functions(body, nid);
	}

	// functions declared inside a function (graphify: `contains` from the outer one, label "name()")
	void nested_functions(TSNode body, const std::string& outer) {
		std::vector<TSNode> stack;
		each_named(body, [&](TSNode c) { stack.push_back(c); });
		std::reverse(stack.begin(), stack.end());
		while (!stack.empty()) {
			TSNode n = stack.back();
			stack.pop_back();
			auto t = type_of(n);
			bool fn = lang == Lang::Python ? t == "function_definition" : (t == "function_declaration" || t == "generator_function_declaration");
			if (fn) {
				std::string name = text(field(n, "name"));
				if (name.empty()) continue;
				std::string nid = make_id({ outer, name });
				std::string kind = has_test_marker(n, name) ? "test" : "function";
				if (!add_node(nid, name + "()", n, kind)) continue;
				add_edge(outer, nid, rel::Contains, line_of(n));
				f.members[outer].emplace(name, nid);
				nested_parent[nid] = outer;
				collect_signature_types(n, nid);
				TSNode b = field(n, "body");
				if (!is_null(b)) {
					bodies.push_back({ nid, "", b, "", n });
					nested_functions(b, nid);
				}
				continue;
			}
			if (cfg.boundary_types.count(t) || (lang != Lang::Python && cfg.class_types.count(t))) continue;
			uint32_t count = ts_node_named_child_count(n);
			for (uint32_t k = count; k-- > 0;) stack.push_back(ts_node_named_child(n, k));
		}
	}

	// a typed field of a class (Java / C# / Kotlin / TypeScript): its type, for `this.x.m()` and `x.m()`
	bool class_field(TSNode node, const std::string& cls) {
		auto t = type_of(node);
		std::vector<std::string> names;
		auto both = [&](const std::string& name) {
			if (name.empty() || names.empty()) return;
			add_var(cls, "this." + name, names[0]);
			add_var(cls, name, names[0]);
		};
		if ((lang == Lang::Java && t == "field_declaration") || (lang == Lang::CSharp && t == "field_declaration")) {
			TSNode decl = lang == Lang::CSharp ? first_named_of(node, { "variable_declaration" }) : node;
			TSNode ty = field(decl, "type");
			if (!is_null(ty) && (type_of(ty) == "generic_type" || type_of(ty) == "generic_name")) ty = nth(ty, 0);
			type_names(ty, names);
			each_named(decl, [&](TSNode d) {
				if (type_of(d) != "variable_declarator") return;
				TSNode name = field(d, "name");
				if (is_null(name)) name = first_named_of(d, { "identifier" });
				both(text(name));
			});
			return true;
		}
		if ((lang == Lang::TypeScript || lang == Lang::Tsx) && t == "public_field_definition") {
			TSNode ty = field(node, "type");
			type_names(ty, names);
			if (names.empty()) {
				TSNode v = field(node, "value");
				if (type_of(v) == "new_expression") names.push_back(text(field(v, "constructor")));
			}
			both(text(field(node, "name")));
			return true;
		}
		if (lang == Lang::Kotlin && t == "property_declaration") {
			TSNode decl = first_named_of(node, { "variable_declaration" });
			type_names(first_named_of(decl, { "user_type" }), names);
			both(text(first_named_of(decl, { "simple_identifier" })));
			return true;
		}
		return false;
	}

	// C++ class member declarations: methods declared in the body, data members (graphify: defines)
	void cpp_member_declaration(TSNode node, const std::string& cls) {
		TSNode decl = field(node, "declarator");
		if (is_null(decl)) {
			each_named(node, [&](TSNode c) { if (cfg.class_types.count(type_of(c))) on_class(c, cls); });
			return;
		}
		if (type_of(decl) == "function_declarator") {
			TSNode name = c_declarator_name(field(decl, "declarator"));
			if (is_null(name)) return;
			std::string n = type_of(name) == "destructor_name" ? "~" + text(first_named_of(name, { "identifier" })) : text(name);
			std::string nid = make_id({ cls, n });
			if (add_node(nid, "." + n + "()", node, "method")) {
				add_edge(cls, nid, rel::Method, line_of(node));
				f.members[cls].emplace(n, nid);
			}
			if (cpp_zero_args(decl)) f.zero_args[nid] = cpp_zero_signature(node, decl);
			return;
		}
		if (type_of(node) == "field_declaration") {
			cpp_type_refs(field(node, "type"), cls, "field", line_of(node));
			// every declarator: `int line = 0, end_line = 0;` is two fields
			uint32_t count = ts_node_child_count(node);
			for (uint32_t i = 0; i < count; ++i) {
				const char* fname = ts_node_field_name_for_child(node, i);
				if (!fname || std::strcmp(fname, "declarator") != 0) continue;
				TSNode d = ts_node_child(node, i);
				if (type_of(d) == "function_declarator") continue;
				{
					// the field's type gives member calls a receiver type (`app_.workspace()`)
					TSNode leaf = c_declarator_name(d);
					std::string ty = cpp_receiver_type(field(node, "type"));
					if (!is_null(leaf) && !ty.empty()) add_var(cls, text(leaf), ty), add_var(cls, "this->" + text(leaf), ty);
				}
				// graphify's _get_cpp_func_name stops at a reference declarator (`Foo& foo_;`): no field
				bool reference = false;
				for (TSNode w = d; !is_null(w) && !reference; w = field(w, "declarator")) reference = type_of(w) == "reference_declarator";
				if (reference) continue;
				TSNode name = c_declarator_name(d);
				if (is_null(name) || type_of(name) != "field_identifier") continue;
				std::string n = text(name);
				std::string nid = make_id({ cls, n });
				if (add_node(nid, n, d, "constant")) add_edge(cls, nid, "defines", line_of(d), "field");
			}
		}
	}

	// graphify's _cpp_member_record signature: comparable only for plain, non-template, non-virtual members
	std::string cpp_zero_signature(TSNode node, TSNode declarator) {
		TSNode function = declarator;
		while (!is_null(function) && (type_of(function) == "pointer_declarator" || type_of(function) == "reference_declarator")) {
			TSNode next = field(function, "declarator");
			if (is_null(next)) next = first_named_of(function, { "function_declarator", "pointer_declarator", "reference_declarator" });
			function = next;
		}
		if (is_null(function) || type_of(function) != "function_declarator") return {};
		TSNode params = field(function, "parameters");
		TSNode type = field(node, "type");
		if (is_null(params) || is_null(type) || ts_node_has_error(node)) return {};
		if (type_of(node) == "function_definition" && is_null(field(node, "body"))) return {};
		if (!is_null(field(node, "default_value"))) return {};
		for (TSNode p = ts_node_parent(node); !is_null(p); p = ts_node_parent(p)) {
			auto pt = type_of(p);
			if (pt == "template_declaration" || pt == "function_definition" || pt == "lambda_expression") return {};
			if (pt.rfind("preproc_", 0) == 0) {
				// a header guard wraps the whole file: any other conditional makes the member uncertain
				TSNode up = ts_node_parent(p);
				if (is_null(up) || type_of(up) != "translation_unit" || pt != "preproc_ifdef") return {};
			}
		}
		uint32_t pend = ts_node_end_byte(params), dstart = ts_node_start_byte(declarator);
		std::string suffix, prefix;
		for (uint32_t i = 0, n = ts_node_named_child_count(function); i < n; ++i) {
			TSNode c = ts_node_named_child(function, i);
			if (ts_node_start_byte(c) < pend || type_of(c) == "comment") continue;
			auto ct = type_of(c);
			if (ct != "type_qualifier" && ct != "ref_qualifier" && ct != "noexcept") return {};
			suffix += text(c) + ",";
		}
		for (uint32_t i = 0, n = ts_node_named_child_count(node); i < n; ++i) {
			TSNode c = ts_node_named_child(node, i);
			if (ts_node_end_byte(c) > dstart || ts_node_eq(c, type)) continue;
			auto ct = type_of(c);
			std::string tx = text(c);
			if (ct == "type_qualifier") prefix += tx + ",";
			else if (!(ct == "storage_class_specifier" && (tx == "static" || tx == "inline" || tx == "constexpr" || tx == "consteval"))) return {};
		}
		std::string ret_decl(src.substr(dstart, ts_node_start_byte(function) - dstart));
		while (!ret_decl.empty() && std::isspace(static_cast<unsigned char>(ret_decl.back()))) ret_decl.pop_back();
		while (!ret_decl.empty() && std::isspace(static_cast<unsigned char>(ret_decl.front()))) ret_decl.erase(0, 1);
		return text(type) + "|" + prefix + "|" + ret_decl + "|" + suffix;
	}

	// graphify's C++ type references: `std::vector<Item>` names std::vector (the context given) and Item
	// (generic_arg); the qualifier is kept whole so the corpus pass can tell `a::Foo` from `b::Foo`
	void cpp_type_refs(TSNode n, const std::string& source, const char* context, int line, bool generic = false) {
		if (is_null(n)) return;
		auto t = type_of(n);
		const char* ctx = generic ? "generic_arg" : context;
		auto push = [&](const std::string& qualifier, const std::string& name) {
			if (name.empty()) return;
			NameRef r;
			r.source = source;
			r.name = name;
			r.qualifier = qualifier;
			r.relation = "references";
			r.context = ctx;
			r.line = line;
			f.refs.push_back(std::move(r));
		};
		if (t == "type_identifier") { push("", text(n)); return; }
		if (t == "template_type") {
			push("", text(field(n, "name")));
			each_named(field(n, "arguments"), [&](TSNode a) { cpp_type_refs(a, source, context, line, true); });
			return;
		}
		if (t == "qualified_identifier") {
			std::string qualifier;
			TSNode cur = n;
			while (!is_null(cur) && type_of(cur) == "qualified_identifier") {
				TSNode scope = field(cur, "scope");
				std::string part = type_of(scope) == "template_type" ? text(field(scope, "name")) : text(scope);
				qualifier += (qualifier.empty() ? "" : "::") + part;
				cur = field(cur, "name");
			}
			if (is_null(cur)) return;
			if (type_of(cur) == "template_type") {
				push(qualifier, text(field(cur, "name")));
				each_named(field(cur, "arguments"), [&](TSNode a) { cpp_type_refs(a, source, context, line, true); });
			} else if (type_of(cur) == "type_identifier" || type_of(cur) == "identifier")
				push(qualifier, text(cur));
			return;
		}
		if (t == "primitive_type" || t == "sized_type_specifier" || t == "auto" || t == "placeholder_type_specifier") return;
		if (t == "class_specifier" || t == "struct_specifier" || t == "enum_specifier" || t == "union_specifier") {
			if (is_null(field(n, "body"))) cpp_type_refs(field(n, "name"), source, context, line, generic);
			return;
		}
		if (t == "type_descriptor") { cpp_type_refs(field(n, "type"), source, context, line, generic); return; }
		if (t == "dependent_type") { each_named(n, [&](TSNode c) { cpp_type_refs(c, source, context, line, generic); }); return; }
	}

	// the class a value of this C++ type calls into: `Foo`, `ns::Foo`, the pointee of a smart pointer
	std::string cpp_receiver_type(TSNode n) {
		if (is_null(n)) return {};
		auto t = type_of(n);
		if (t == "type_identifier") return text(n);
		if (t == "template_type") {
			std::string name = text(field(n, "name"));
			if (name == "unique_ptr" || name == "shared_ptr" || name == "weak_ptr" || name == "optional") {
				TSNode arg = first_named_of(field(n, "arguments"), { "type_descriptor" });
				return is_null(arg) ? std::string() : cpp_receiver_type(field(arg, "type"));
			}
			return name;
		}
		if (t == "qualified_identifier") {
			TSNode name = field(n, "name");
			std::string scope = text(field(n, "scope"));
			if (type_of(name) == "template_type" || scope == "std") {
				std::string inner = cpp_receiver_type(name);
				return scope == "std" || inner.empty() ? inner : scope + "::" + inner;
			}
			return text(n);
		}
		return {};
	}

	// a function declarator (under pointer/reference wrappers) whose parameter list is empty
	bool cpp_zero_args(TSNode decl) {
		while (!is_null(decl) && type_of(decl) != "function_declarator") decl = field(decl, "declarator");
		if (is_null(decl)) return false;
		TSNode params = field(decl, "parameters");
		return !is_null(params) && ts_node_named_child_count(params) == 0;
	}

	// `const f = () => {}` / `const x = require('y')` at a module's top level
	void js_declarations(TSNode node) {
		each_named(node, [&](TSNode d) {
			if (type_of(d) != "variable_declarator") return;
			TSNode value = field(d, "value");
			TSNode name = field(d, "name");
			if (is_null(value) || is_null(name)) return;
			auto vt = type_of(value);
			if (vt == "call_expression" && text(field(value, "function")) == "require") {
				TSNode args = field(value, "arguments");
				TSNode str = first_named_of(args, { "string" });
				if (!is_null(str)) {
					ImportFact imp;
					imp.module = strip_quotes(text(str));
					imp.alias = type_of(name) == "identifier" ? text(name) : std::string();
					imp.line = line_of(d);
					f.imports.push_back(std::move(imp));
				}
				if (type_of(name) == "identifier") {
					std::string n = text(name);
					std::string nid = make_id({ f.stem, n });
					if (add_node(nid, n, d, "constant")) add_edge(f.file_id, nid, rel::Contains, line_of(d));
				}
				return;
			}
			if ((vt == "arrow_function" || vt == "function_expression" || vt == "function") && type_of(name) == "identifier" &&
				type_of(node) == "lexical_declaration") {
				std::string n = text(name);
				std::string nid = make_id({ f.stem, n });
				std::string kind = has_test_marker(value, n) ? "test" : "function";
				if (!add_node(nid, n + "()", d, kind)) return;
				add_edge(f.file_id, nid, rel::Contains, line_of(d));
				f.top_functions.emplace(n, nid);
				collect_signature_types(value, nid);
				TSNode body = field(value, "body");
				if (!is_null(body)) bodies.push_back({ nid, "", body, "", value });
				return;
			}
			// a module-level binding graphify keeps as a node: exported ones, and non-literal values
			if (type_of(name) != "identifier") return;
			bool exported = type_of(ts_node_parent(node)) == "export_statement";
			static const std::set<std::string, std::less<>> literals = { "number", "string", "true", "false", "null",
				"undefined", "template_string", "regex", "unary_expression", "binary_expression" };
			if (!exported && literals.count(vt)) return;
			if (!exported && type_of(node) == "variable_declaration") return;
			std::string n = text(name);
			std::string nid = make_id({ f.stem, n });
			if (add_node(nid, n, d, "constant")) add_edge(f.file_id, nid, rel::Contains, line_of(d));
		});
	}

	void go_type(TSNode spec) {
		std::string name = text(field(spec, "name"));
		if (name.empty()) return;
		TSNode ty = field(spec, "type");
		std::string kind = "class";
		if (!is_null(ty)) {
			if (type_of(ty) == "struct_type") kind = "struct";
			else if (type_of(ty) == "interface_type") kind = "interface";
		}
		std::string nid = make_id({ dir, name });
		if (!add_node(nid, name, spec, kind)) return;
		add_edge(f.file_id, nid, rel::Contains, line_of(spec));
		f.top_classes.emplace(name, nid);
		f.class_kind[nid] = kind;
	}

	void rust_impl(TSNode node) {
		TSNode ty = field(node, "type");
		TSNode trait = field(node, "trait");
		std::string type_name = text(ty);
		if (!is_null(ty) && type_of(ty) == "generic_type") type_name = text(field(ty, "type"));
		type_name = last_segment(type_name);
		if (type_name.empty()) return;
		auto it = f.top_classes.find(type_name);
		std::string cls = it != f.top_classes.end() ? it->second : std::string();
		std::string owner = cls.empty() ? make_id({ f.stem, type_name }) : cls;
		if (!is_null(trait) && !cls.empty()) {
			std::string tn = text(trait);
			if (type_of(trait) == "generic_type") tn = text(field(trait, "type"));
			NameRef r;
			r.source = cls;
			r.name = last_segment(tn);
			r.qualifier = qualifier_of(tn);
			r.relation = rel::Implements;
			r.line = line_of(node);
			f.refs.push_back(std::move(r));
		}
		TSNode body = field(node, "body");
		if (is_null(body)) return;
		each_named(body, [&](TSNode c) {
			if (type_of(c) != "function_item") return;
			std::string name = text(field(c, "name"));
			if (name.empty()) return;
			std::string nid = make_id({ owner, name });
			std::string kind = has_test_marker(c, name) ? "test" : "method";
			if (!add_node(nid, "." + name + "()", c, kind)) return;
			if (!cls.empty()) {
				add_edge(cls, nid, rel::Method, line_of(c));
				f.members[cls].emplace(name, nid);
			} else {
				add_edge(f.file_id, nid, rel::Contains, line_of(c));
				f.out_of_class_methods.emplace_back(type_name, nid, line_of(c));
			}
			collect_signature_types(c, nid);
			TSNode b = field(c, "body");
			if (!is_null(b)) bodies.push_back({ nid, cls, b, cls.empty() ? type_name : std::string(), c });
		});
	}

	// ---- bases and signature types ----

	void push_ref(const std::string& source, std::string written, const char* relation, const char* context, int line) {
		if (written.empty()) return;
		// generics: List<Item> -> List
		size_t lt = written.find('<');
		if (lt != std::string::npos) written = written.substr(0, lt);
		NameRef r;
		r.source = source;
		r.name = last_segment(written);
		r.qualifier = qualifier_of(written);
		r.relation = relation;
		r.context = context;
		r.line = line;
		if (!r.name.empty()) f.refs.push_back(std::move(r));
	}

	void collect_bases(TSNode node, const std::string& nid) {
		int line = line_of(node);
		auto add_types = [&](TSNode n, const char* relation) {
			if (is_null(n)) return;
			std::function<void(TSNode)> rec = [&](TSNode c) {
				auto t = type_of(c);
				if (t == "type_identifier" || t == "identifier" || t == "constant" || t == "name" || t == "scoped_type_identifier" ||
					t == "qualified_identifier" || t == "qualified_name" || t == "scoped_identifier" || t == "attribute" ||
					t == "scope_resolution" || t == "member_expression" || t == "nested_type_identifier") {
					push_ref(nid, text(c), relation, "", line);
					return;
				}
				if (t == "generic_type" || t == "generic_name") {
					TSNode base = field(c, "type");
					if (is_null(base)) base = first_named_of(c, { "type_identifier", "identifier", "scoped_type_identifier" });
					if (!is_null(base)) push_ref(nid, text(base), relation, "", line);
					return;
				}
				if (t == "type_arguments" || t == "argument_list" && lang != Lang::Python) return;
				if (t == "keyword_argument") return;
				each_named(c, rec);
			};
			rec(n);
		};
		switch (lang) {
		case Lang::Python: add_types(field(node, "superclasses"), rel::Inherits); break;
		case Lang::JavaScript:
		case Lang::TypeScript:
		case Lang::Tsx: {
			TSNode her = first_named_of(node, { "class_heritage" });
			if (!is_null(her)) {
				each_named(her, [&](TSNode c) {
					if (type_of(c) == "extends_clause") {
						TSNode v = field(c, "value");
						add_types(is_null(v) ? c : v, rel::Inherits);
					} else if (type_of(c) == "implements_clause") {
						each_named(c, [&](TSNode ty) {
							push_ref(nid, type_of(ty) == "generic_type" ? text(field(ty, "name")) : text(ty), rel::Implements, "type", line);
						});
					} else add_types(c, rel::Inherits); // JS: class_heritage holds the expression
				});
			}
			TSNode ext = first_named_of(node, { "extends_type_clause" }); // interface X extends Y
			if (!is_null(ext)) add_types(ext, rel::Inherits);
			break;
		}
		case Lang::Java: {
			TSNode sup = field(node, "superclass");
			if (!is_null(sup)) add_types(sup, rel::Inherits);
			TSNode ifs = field(node, "interfaces");
			if (!is_null(ifs)) add_types(ifs, rel::Implements);
			TSNode ext = first_named_of(node, { "extends_interfaces" });
			if (!is_null(ext)) add_types(ext, rel::Inherits);
			break;
		}
		case Lang::CSharp: {
			TSNode bl = first_named_of(node, { "base_list" });
			if (!is_null(bl)) add_types(bl, "base"); // classified by resolve.cpp (interface or class)
			break;
		}
		case Lang::Cpp: {
			TSNode bl = first_named_of(node, { "base_class_clause" });
			if (!is_null(bl)) add_types(bl, rel::Inherits);
			break;
		}
		case Lang::Ruby: {
			TSNode sup = field(node, "superclass");
			if (!is_null(sup)) add_types(sup, rel::Inherits);
			break;
		}
		case Lang::Php: {
			TSNode bc = first_named_of(node, { "base_clause" });
			if (!is_null(bc)) add_types(bc, rel::Inherits);
			TSNode ic = first_named_of(node, { "class_interface_clause" });
			if (!is_null(ic)) add_types(ic, rel::Implements);
			break;
		}
		case Lang::Kotlin: {
			std::function<void(TSNode)> spec = [&](TSNode c) {
				if (type_of(c) == "delegation_specifiers") { each_named(c, spec); return; }
				if (type_of(c) != "delegation_specifier") return;
				TSNode inv = first_named_of(c, { "constructor_invocation" });
				TSNode ut = first_named_of(is_null(inv) ? c : inv, { "user_type" });
				if (is_null(ut)) return;
				TSNode id = first_named_of(ut, { "type_identifier", "simple_identifier" });
				push_ref(nid, text(is_null(id) ? ut : id), is_null(inv) ? "kotlin_base" : rel::Inherits, "", line);
			};
			each_named(node, spec);
			break;
		}
		case Lang::Rust: {
			if (type_of(node) == "trait_item") {
				TSNode b = field(node, "bounds");
				if (!is_null(b)) add_types(b, rel::Inherits);
			}
			break;
		}
		default: break;
		}
	}

	// the type names under a type node (graphify's _*_collect_type_refs, simplified)
	void type_names(TSNode n, std::vector<std::string>& out) {
		if (is_null(n)) return;
		auto t = type_of(n);
		if (t == "type_identifier" || t == "user_type" && lang != Lang::Kotlin || t == "class_type") { out.push_back(text(n)); return; }
		if (t == "identifier" && (lang == Lang::Python || lang == Lang::CSharp)) { out.push_back(text(n)); return; }
		if (t == "name" && lang == Lang::Php) { out.push_back(text(n)); return; }
		if (t == "qualified_type") { out.push_back(text(field(n, "package")) + "." + text(field(n, "name"))); return; }
		if (t == "scoped_type_identifier" || t == "qualified_identifier" || t == "qualified_name" || t == "attribute" ||
			t == "scoped_identifier") {
			out.push_back(text(n));
			return;
		}
		if (t == "predefined_type" || t == "primitive_type" || t == "string" || t == "none") return;
		each_named(n, [&](TSNode c) { type_names(c, out); });
	}

	void collect_signature_types(TSNode fn, const std::string& nid) {
		int line = line_of(fn);
		TSNode params = field(fn, "parameters");
		if (lang == Lang::Kotlin) params = first_named_of(fn, { "function_value_parameters" });
		if (lang == Lang::C || lang == Lang::Cpp) {
			TSNode d = field(fn, "declarator");
			for (int g = 0; g < 8 && !is_null(d) && type_of(d) != "function_declarator"; ++g) d = field(d, "declarator");
			if (!is_null(d)) params = field(d, "parameters");
		}
		std::vector<std::string> names;
		each_named(params, [&](TSNode p) {
			TSNode ty = field(p, "type");
			if (is_null(ty)) ty = first_named_of(p, { "user_type", "type_annotation", "type", "nullable_type" });
			if (is_null(ty)) return;
			size_t before = names.size();
			type_names(ty, names);
			if (lang == Lang::Cpp) cpp_type_refs(ty, nid, "parameter_type", line);
			else
				for (size_t i = before; i < names.size(); ++i) push_ref(nid, names[i], "references", "parameter_type", line);
			// typed parameters give the call pass a receiver type
			TSNode pname = field(p, "name");
			if (is_null(pname)) pname = field(p, "pattern");
			if (is_null(pname)) pname = field(p, "declarator");
			if (is_null(pname)) pname = first_named_of(p, { "identifier", "simple_identifier", "variable_name" });
			if (lang == Lang::Python && is_null(pname)) pname = first_named_of(p, { "identifier" });
			if (!is_null(pname) && names.size() > before) {
				TSNode leaf = (lang == Lang::C || lang == Lang::Cpp) ? c_declarator_name(pname) : pname;
				if (!is_null(leaf)) add_var(nid, text(leaf), names[before]);
			}
		});
		names.clear();
		TSNode ret = field(fn, "return_type");
		if (is_null(ret)) ret = field(fn, "result");
		if (is_null(ret) && (lang == Lang::Java || lang == Lang::CSharp || lang == Lang::C || lang == Lang::Cpp)) ret = field(fn, "type");
		if (is_null(ret) && lang == Lang::CSharp) ret = field(fn, "returns");
		if (is_null(ret) && lang == Lang::Kotlin) {
			bool after_params = false;
			each_named(fn, [&](TSNode c) {
				if (type_of(c) == "function_value_parameters") after_params = true;
				else if (after_params && is_null(ret) && (type_of(c) == "user_type" || type_of(c) == "nullable_type")) ret = c;
			});
		}
		if (lang == Lang::Cpp) { cpp_type_refs(ret, nid, "return_type", line); return; }
		type_names(ret, names);
		for (auto& n : names) push_ref(nid, n, "references", "return_type", line);
	}

	void add_var(const std::string& scope, std::string var, const std::string& type) {
		if (var.empty() || type.empty()) return;
		if (lang == Lang::Php && !var.empty() && var[0] == '$') var = var.substr(1);
		VarType v;
		v.scope = scope;
		v.var = var;
		std::string ty = type;
		size_t lt = ty.find('<');
		if (lt != std::string::npos) ty = ty.substr(0, lt);
		while (!ty.empty() && (ty.front() == '&' || ty.front() == '*')) ty.erase(ty.begin());
		v.type = last_segment(ty);
		v.qualifier = qualifier_of(ty);
		f.vars.push_back(std::move(v));
	}

	// ---- imports ----

	void on_import(TSNode node) {
		int line = line_of(node);
		switch (lang) {
		case Lang::Python: {
			if (type_of(node) == "import_statement") {
				each_named(node, [&](TSNode c) {
					ImportFact imp;
					imp.line = line;
					if (type_of(c) == "dotted_name") imp.module = text(c);
					else if (type_of(c) == "aliased_import") {
						imp.module = text(field(c, "name"));
						imp.alias = text(field(c, "alias"));
					} else return;
					f.imports.push_back(std::move(imp));
				});
				return;
			}
			ImportFact imp;
			imp.line = line;
			imp.module = text(field(node, "module_name"));
			uint32_t count = ts_node_named_child_count(node);
			for (uint32_t i = 0; i < count; ++i) {
				TSNode c = nth(node, i);
				const char* fname = ts_node_field_name_for_named_child(node, i);
				if (type_of(c) == "wildcard_import") imp.wildcard = true;
				if (!fname || std::strcmp(fname, "name") != 0) continue;
				if (type_of(c) == "dotted_name") imp.names.emplace_back(text(c), text(c));
				else if (type_of(c) == "aliased_import") imp.names.emplace_back(text(field(c, "name")), text(field(c, "alias")));
			}
			f.imports.push_back(std::move(imp));
			return;
		}
		case Lang::JavaScript:
		case Lang::TypeScript:
		case Lang::Tsx: {
			TSNode source = field(node, "source");
			if (is_null(source)) return; // export of a declaration: walked by the caller
			ImportFact imp;
			imp.line = line;
			imp.module = strip_quotes(text(source));
			imp.reexport = type_of(node) == "export_statement";
			std::function<void(TSNode)> rec = [&](TSNode c) {
				auto t = type_of(c);
				if (t == "import_specifier" || t == "export_specifier") {
					std::string name = text(field(c, "name"));
					std::string alias = text(field(c, "alias"));
					imp.names.emplace_back(name, alias.empty() ? name : alias);
					return;
				}
				if (t == "namespace_import" || t == "namespace_export") {
					TSNode id = first_named_of(c, { "identifier" });
					if (!is_null(id)) imp.alias = text(id);
					else imp.wildcard = true;
					return;
				}
				if (t == "identifier" && type_of(ts_node_parent(c)) == "import_clause") {
					imp.is_default = true;
					imp.names.emplace_back("default", text(c));
					return;
				}
				if (t == "string") return;
				each_named(c, rec);
			};
			each_named(node, rec);
			if (imp.reexport && imp.names.empty() && imp.alias.empty()) imp.wildcard = true;
			f.imports.push_back(std::move(imp));
			return;
		}
		case Lang::Java: {
			ImportFact imp;
			imp.line = line;
			TSNode id = first_named_of(node, { "scoped_identifier", "identifier" });
			imp.module = text(id);
			imp.wildcard = !is_null(first_named_of(node, { "asterisk" }));
			f.imports.push_back(std::move(imp));
			return;
		}
		case Lang::Kotlin: {
			ImportFact imp;
			imp.line = line;
			TSNode id = first_named_of(node, { "identifier", "qualified_identifier" });
			imp.module = text(id);
			std::string all = text(node);
			imp.wildcard = all.find(".*") != std::string::npos;
			TSNode alias = first_named_of(node, { "import_alias" });
			if (!is_null(alias)) imp.alias = text(first_named_of(alias, { "simple_identifier", "type_identifier", "identifier" }));
			f.imports.push_back(std::move(imp));
			return;
		}
		case Lang::CSharp: {
			ImportFact imp;
			imp.line = line;
			TSNode id = first_named_of(node, { "qualified_name", "identifier", "name_equals" });
			if (!is_null(id) && type_of(id) == "name_equals") {
				imp.alias = text(first_named_of(id, { "identifier" }));
				TSNode target = ts_node_next_named_sibling(id);
				imp.module = text(target);
			} else imp.module = text(id);
			f.imports.push_back(std::move(imp));
			return;
		}
		case Lang::C:
		case Lang::Cpp: {
			TSNode path = field(node, "path");
			ImportFact imp;
			imp.line = line;
			imp.system = type_of(path) == "system_lib_string";
			imp.module = strip_quotes(text(path));
			if (!imp.module.empty()) f.imports.push_back(std::move(imp));
			return;
		}
		case Lang::Php: {
			ImportFact imp;
			imp.line = line;
			TSNode q = first_named_of(node, { "qualified_name", "name" });
			imp.module = text(q);
			TSNode alias = field(node, "alias");
			if (!is_null(alias)) imp.alias = text(alias);
			if (!imp.module.empty() && imp.module[0] == '\\') imp.module.erase(0, 1);
			f.imports.push_back(std::move(imp));
			return;
		}
		case Lang::Go: {
			std::function<void(TSNode)> rec = [&](TSNode c) {
				if (type_of(c) == "import_spec") {
					ImportFact imp;
					imp.line = line_of(c);
					imp.module = strip_quotes(text(field(c, "path")));
					TSNode name = field(c, "name");
					if (!is_null(name)) imp.alias = text(name);
					f.imports.push_back(std::move(imp));
					return;
				}
				each_named(c, rec);
			};
			rec(node);
			return;
		}
		case Lang::Rust: {
			std::function<void(TSNode, const std::string&)> rec = [&](TSNode c, const std::string& prefix) {
				auto t = type_of(c);
				if (t == "scoped_use_list") {
					std::string p = text(field(c, "path"));
					std::string full = prefix.empty() ? p : prefix + "::" + p;
					TSNode list = field(c, "list");
					each_named(list, [&](TSNode item) { rec(item, full); });
					return;
				}
				if (t == "use_list") { each_named(c, [&](TSNode item) { rec(item, prefix); }); return; }
				ImportFact imp;
				imp.line = line;
				if (t == "use_as_clause") {
					std::string p = text(field(c, "path"));
					imp.module = prefix.empty() ? p : prefix + "::" + p;
					imp.alias = text(field(c, "alias"));
				} else if (t == "use_wildcard") {
					std::string p = text(c);
					if (p.size() >= 3) p = p.substr(0, p.size() - 3);
					imp.module = prefix.empty() ? p : prefix + "::" + p;
					imp.wildcard = true;
				} else {
					std::string p = text(c);
					imp.module = prefix.empty() ? p : prefix + "::" + p;
				}
				if (!imp.module.empty()) f.imports.push_back(std::move(imp));
			};
			TSNode arg = field(node, "argument");
			if (!is_null(arg)) rec(arg, "");
			return;
		}
		default: return;
		}
	}

	// ---- the call pass (graphify's walk_calls over each function body) ----

	bool is_self(const std::string& receiver, const std::string& fid) const {
		if (receiver.empty()) return false;
		switch (lang) {
		case Lang::Python: return receiver == "self" || receiver == "cls";
		case Lang::Ruby: return receiver == "self";
		case Lang::Php: return receiver == "$this" || receiver == "self" || receiver == "static";
		case Lang::Rust: return receiver == "self" || receiver == "Self";
		case Lang::Go: {
			auto it = self_names.find(fid);
			return it != self_names.end() && it->second == receiver;
		}
		default: return receiver == "this";
		}
	}

	void on_call(TSNode n, const Body& b) {
		auto t = type_of(n);
		CallFact c;
		c.caller = b.fid;
		c.caller_class = b.cls;
		c.owner_name = b.owner_name;
		c.line = line_of(n);
		switch (lang) {
		case Lang::Kotlin: {
			TSNode callee = nth(n, 0);
			if (is_null(callee)) return;
			if (type_of(callee) == "simple_identifier") c.name = text(callee);
			else if (type_of(callee) == "navigation_expression") {
				TSNode recv = nth(callee, 0);
				TSNode suffix = first_named_of(callee, { "navigation_suffix" });
				c.receiver = text(recv);
				c.name = text(first_named_of(suffix, { "simple_identifier" }));
			} else return;
			break;
		}
		case Lang::Bash: {
			c.name = text(field(n, "name"));
			if (c.name == "source" || c.name == ".") return;
			break;
		}
		case Lang::Java: {
			if (t == "object_creation_expression") {
				TSNode ty = field(n, "type");
				c.name = type_of(ty) == "generic_type" ? text(first_named_of(ty, { "type_identifier" })) : last_segment(text(ty));
				c.is_new = true;
			} else {
				c.name = text(field(n, "name"));
				TSNode obj = field(n, "object");
				if (!is_null(obj)) c.receiver = text(obj);
			}
			break;
		}
		case Lang::Ruby: {
			c.name = text(field(n, "method"));
			TSNode recv = field(n, "receiver");
			if (!is_null(recv)) c.receiver = text(recv);
			if (c.name == "new" && !c.receiver.empty()) {
				c.name = last_segment(c.receiver);
				c.receiver.clear();
				c.is_new = true;
			}
			if (c.name == "require" || c.name == "require_relative" || c.name == "include" || c.name == "extend" ||
				c.name == "attr_accessor" || c.name == "attr_reader" || c.name == "attr_writer")
				return;
			break;
		}
		case Lang::Php: {
			if (t == "function_call_expression") c.name = last_segment(text(field(n, "function")));
			else if (t == "scoped_call_expression") {
				c.name = text(field(n, "name"));
				c.receiver = last_segment(text(field(n, "scope")));
			} else if (t == "object_creation_expression") {
				TSNode name = first_named_of(n, { "name", "qualified_name" });
				c.name = last_segment(text(name));
				c.is_new = true;
			} else {
				c.name = text(field(n, "name"));
				c.receiver = text(field(n, "object"));
			}
			break;
		}
		case Lang::CSharp: {
			if (t == "object_creation_expression") {
				TSNode ty = field(n, "type");
				c.name = type_of(ty) == "generic_name" ? text(first_named_of(ty, { "identifier" })) : last_segment(text(ty));
				c.is_new = true;
			} else {
				TSNode fn = field(n, "function");
				if (type_of(fn) == "member_access_expression") {
					TSNode name = field(fn, "name");
					c.name = type_of(name) == "generic_name" ? text(first_named_of(name, { "identifier" })) : text(name);
					c.receiver = text(field(fn, "expression"));
				} else if (type_of(fn) == "generic_name") c.name = text(first_named_of(fn, { "identifier" }));
				else c.name = text(fn);
			}
			break;
		}
		case Lang::Rust: {
			if (t == "macro_invocation") return;
			TSNode fn = field(n, "function");
			auto ft = type_of(fn);
			if (ft == "identifier") c.name = text(fn);
			else if (ft == "field_expression") {
				c.name = text(field(fn, "field"));
				c.receiver = text(field(fn, "value"));
			} else if (ft == "scoped_identifier") {
				c.name = text(field(fn, "name"));
				c.receiver = last_segment(text(field(fn, "path")));
				if (c.receiver == "Self") c.receiver = "self";
			} else if (ft == "generic_function") {
				c.name = last_segment(text(field(fn, "function")));
			} else return;
			break;
		}
		default: {
			if (t == "new_expression") {
				TSNode ctor = field(n, "constructor");
				c.name = last_segment(text(ctor));
				c.is_new = true;
				break;
			}
			if (t == "jsx_opening_element" || t == "jsx_self_closing_element") {
				std::string name = text(field(n, "name"));
				if (name.empty() || !std::isupper(static_cast<unsigned char>(name[0]))) return;
				if (name.find('.') != std::string::npos) {
					c.receiver = qualifier_of(name);
					name = last_segment(name);
				}
				c.name = name;
				break;
			}
			TSNode fn = cfg.call_function_field.empty() ? nth(n, 0) : field(n, cfg.call_function_field.c_str());
			if (is_null(fn)) return;
			auto ft = type_of(fn);
			if (cfg.call_accessor_types.count(ft)) {
				if (ft == "qualified_identifier") {
					c.name = last_segment(text(fn));
					c.receiver = qualifier_of(text(fn));
				} else {
					c.name = text(field(fn, cfg.call_accessor_field.c_str()));
					c.receiver = text(field(fn, cfg.call_object_field.c_str()));
				}
			} else if (ft == "identifier" || ft == "field_identifier") c.name = text(fn);
			else if (ft == "template_function") c.name = last_segment(text(field(fn, "name")));
			else return;
			if (lang == Lang::Python && c.receiver.rfind("super(", 0) == 0) c.receiver = "super";
			break;
		}
		}
		if (c.name.empty()) return;
		f.calls.push_back(std::move(c));
	}

	// local variable types from assignments (`c = Counter()`, `const c = new C()`, `st := &util.Store{}`)
	void on_assignment(TSNode n, const Body& b) {
		auto t = type_of(n);
		auto ctor_type = [&](TSNode v) -> std::string {
			if (is_null(v)) return {};
			auto vt = type_of(v);
			if (vt == "unary_expression") v = field(v, "operand"), vt = type_of(v);
			if (vt == "await_expression") v = nth(v, 0), vt = type_of(v);
			if (vt == "new_expression") return text(field(v, "constructor"));
			if (vt == "object_creation_expression") {
				TSNode ty = field(v, "type");
				if (!is_null(ty)) return type_of(ty) == "generic_type" || type_of(ty) == "generic_name" ? text(nth(ty, 0)) : text(ty);
				return text(first_named_of(v, { "name", "qualified_name" }));
			}
			if (vt == "composite_literal") {
				TSNode ty = field(v, "type");
				if (type_of(ty) == "qualified_type") return text(field(ty, "package")) + "." + text(field(ty, "name"));
				return text(ty);
			}
			if (vt == "call" && lang == Lang::Python) {
				std::string fn = text(field(v, "function"));
				std::string leaf = last_segment(fn);
				if (!leaf.empty() && std::isupper(static_cast<unsigned char>(leaf[0]))) return fn;
				return {};
			}
			if (vt == "call_expression" && (lang == Lang::Kotlin || lang == Lang::Rust)) {
				TSNode fn = nth(v, 0);
				if (lang == Lang::Rust) fn = field(v, "function");
				std::string name = text(fn);
				if (lang == Lang::Rust && type_of(fn) == "scoped_identifier") name = text(field(fn, "path"));
				std::string leaf = last_segment(name);
				if (!leaf.empty() && std::isupper(static_cast<unsigned char>(leaf[0]))) return name;
				return {};
			}
			if (vt == "struct_expression") return text(field(v, "name"));
			if (vt == "call" && lang == Lang::Ruby && text(field(v, "method")) == "new") return text(field(v, "receiver"));
			return {};
		};
		switch (lang) {
		case Lang::Python:
			if (t == "assignment") {
				TSNode left = field(n, "left");
				if (type_of(left) == "identifier") {
					TSNode ty = field(n, "type");
					std::vector<std::string> names;
					type_names(ty, names);
					std::string type = names.empty() ? ctor_type(field(n, "right")) : names[0];
					add_var(b.fid, text(left), type);
				} else if (type_of(left) == "attribute" && !b.cls.empty()) {
					// `self.pool = ConnectionPool()`: the instance attribute's type, for `self.pool.get()`
					std::string obj = text(field(left, "object"));
					if (obj == "self" || obj == "cls") {
						std::vector<std::string> names;
						type_names(field(n, "type"), names);
						std::string type = names.empty() ? ctor_type(field(n, "right")) : names[0];
						add_var(b.cls, "self." + text(field(left, "attribute")), type);
					}
				}
			}
			break;
		case Lang::JavaScript:
		case Lang::TypeScript:
		case Lang::Tsx:
			if (t == "variable_declarator") {
				TSNode name = field(n, "name");
				if (type_of(name) != "identifier") break;
				std::vector<std::string> names;
				type_names(field(n, "type"), names);
				add_var(b.fid, text(name), names.empty() ? ctor_type(field(n, "value")) : names[0]);
			} else if (t == "assignment_expression" && !b.cls.empty()) {
				TSNode left = field(n, "left");
				if (type_of(left) == "member_expression" && text(field(left, "object")) == "this")
					add_var(b.cls, "this." + text(field(left, "property")), ctor_type(field(n, "right")));
			}
			break;
		case Lang::Go:
			if (t == "short_var_declaration" || t == "assignment_statement") {
				TSNode left = nth(field(n, "left"), 0);
				TSNode right = nth(field(n, "right"), 0);
				if (!is_null(left) && type_of(left) == "identifier") add_var(b.fid, text(left), ctor_type(right));
			} else if (t == "var_spec") {
				TSNode name = field(n, "name");
				std::vector<std::string> names;
				type_names(field(n, "type"), names);
				if (!names.empty()) add_var(b.fid, text(name), names[0]);
			}
			break;
		case Lang::Java:
		case Lang::CSharp:
			if (t == "local_variable_declaration" || t == "variable_declaration") {
				TSNode ty = field(n, "type");
				std::string type = text(ty);
				if (!is_null(ty) && (type_of(ty) == "generic_type" || type_of(ty) == "generic_name")) type = text(nth(ty, 0));
				each_named(n, [&](TSNode d) {
					if (type_of(d) != "variable_declarator") return;
					TSNode name = field(d, "name");
					if (is_null(name)) name = first_named_of(d, { "identifier" });
					std::string ty2 = type;
					if (type == "var") ty2 = ctor_type(field(d, "value"));
					if (ty2.empty() || type == "var") {
						TSNode val = first_named_of(d, { "object_creation_expression" });
						if (!is_null(val)) ty2 = ctor_type(val);
					}
					add_var(b.fid, text(name), ty2);
				});
			}
			break;
		case Lang::Cpp:
		case Lang::C:
			if (t == "declaration") {
				std::vector<std::string> names;
				type_names(field(n, "type"), names);
				if (names.empty()) break;
				each_named(n, [&](TSNode d) {
					auto dt = type_of(d);
					if (dt == "identifier") add_var(b.fid, text(d), names[0]);
					else if (dt == "init_declarator" || dt == "pointer_declarator" || dt == "reference_declarator") {
						TSNode leaf = c_declarator_name(d);
						if (!is_null(leaf)) add_var(b.fid, text(leaf), names[0]);
					}
				});
			}
			break;
		case Lang::Kotlin:
			if (t == "property_declaration") {
				TSNode decl = first_named_of(n, { "variable_declaration" });
				TSNode name = first_named_of(decl, { "simple_identifier" });
				std::vector<std::string> names;
				type_names(first_named_of(decl, { "user_type" }), names);
				std::string type = names.empty() ? ctor_type(first_named_of(n, { "call_expression" })) : names[0];
				add_var(b.fid, text(name), type);
			}
			break;
		case Lang::Rust:
			if (t == "let_declaration") {
				TSNode pat = field(n, "pattern");
				std::vector<std::string> names;
				type_names(field(n, "type"), names);
				std::string type = names.empty() ? ctor_type(field(n, "value")) : names[0];
				if (type_of(pat) == "identifier") add_var(b.fid, text(pat), type);
			}
			break;
		case Lang::Php:
			if (t == "assignment_expression") {
				TSNode left = field(n, "left");
				if (type_of(left) == "variable_name") add_var(b.fid, text(left), ctor_type(field(n, "right")));
			}
			break;
		case Lang::Ruby:
			if (t == "assignment") {
				TSNode left = field(n, "left");
				if (type_of(left) == "identifier") add_var(b.fid, text(left), ctor_type(field(n, "right")));
			}
			break;
		default: break;
		}
	}

	void call_pass() {
		for (size_t i = 0; i < bodies.size(); ++i) {
			const Body b = bodies[i];
			std::vector<TSNode> stack{ b.node };
			while (!stack.empty()) {
				TSNode n = stack.back();
				stack.pop_back();
				auto t = type_of(n);
				if (!ts_node_eq(n, b.node) && cfg.boundary_types.count(t)) continue;
				if (cfg.class_types.count(t)) continue;
				if (cfg.call_types.count(t)) on_call(n, b);
				on_assignment(n, b);
				uint32_t count = ts_node_named_child_count(n);
				for (uint32_t k = count; k-- > 0;) stack.push_back(nth(n, k));
			}
		}
	}

	// the script's own top-level commands (graphify/extractors/bash.py: the "<file> script" node)
	void bash_entry(TSNode root) {
		std::string ext = f.rel.substr(f.stem.size());
		if (!ext.empty() && ext[0] == '.') ext.erase(0, 1);
		std::string entry = normalize_id(f.stem) + "_" + normalize_id(ext) + "__entry";
		size_t slash = f.rel.rfind('/');
		std::string base = slash == std::string::npos ? f.rel : f.rel.substr(slash + 1);
		Node n;
		if (seen.insert(entry).second) {
			n.id = entry;
			n.label = base + " script";
			n.source_file = f.rel;
			n.source_location = "L1";
			n.line = 1;
			n.end_line = end_line_of(root);
			n.kind = "module";
			n.language = "bash";
			f.local.nodes.push_back(std::move(n));
			add_edge(f.file_id, entry, rel::Contains, 1);
		}
		Body b{ entry, "", root, "", root };
		std::vector<TSNode> stack;
		each_named(root, [&](TSNode c) { stack.push_back(c); });
		std::reverse(stack.begin(), stack.end());
		while (!stack.empty()) {
			TSNode c = stack.back();
			stack.pop_back();
			auto t = type_of(c);
			if (t == "function_definition") continue;
			if (t == "command") {
				std::string name = text(field(c, "name"));
				if (name == "source" || name == ".") {
					TSNode arg = field(c, "argument");
					if (!is_null(arg)) {
						ImportFact imp;
						imp.module = strip_quotes(text(arg));
						imp.line = line_of(c);
						f.imports.push_back(std::move(imp));
					}
					continue;
				}
				on_call(c, b);
			}
			uint32_t count = ts_node_named_child_count(c);
			for (uint32_t k = count; k-- > 0;) stack.push_back(nth(c, k));
		}
		// `source` inside functions too
		for (auto& body : bodies) {
			std::vector<TSNode> st{ body.node };
			while (!st.empty()) {
				TSNode c = st.back();
				st.pop_back();
				if (type_of(c) == "command") {
					std::string name = text(field(c, "name"));
					if (name == "source" || name == ".") {
						TSNode arg = field(c, "argument");
						if (!is_null(arg)) {
							ImportFact imp;
							imp.module = strip_quotes(text(arg));
							imp.line = line_of(c);
							f.imports.push_back(std::move(imp));
						}
					}
				}
				uint32_t count = ts_node_named_child_count(c);
				for (uint32_t k = count; k-- > 0;) st.push_back(nth(c, k));
			}
		}
	}

	// ---- Python docstrings and rationale comments (graphify's _extract_python_rationale) ----

	void add_rationale(const std::string& raw, int line, const std::string& parent) {
		std::string rid = make_id({ f.stem, "rationale", std::to_string(line) });
		if (seen.insert(rid).second) {
			Node n;
			n.id = rid;
			n.label = shorten_label(raw);
			n.file_type = "rationale";
			n.source_file = f.rel;
			n.source_location = loc(line);
			n.line = n.end_line = line;
			n.kind = "rationale";
			n.language = lang_name(lang);
			f.local.nodes.push_back(std::move(n));
		}
		Edge e;
		e.source = rid;
		e.target = parent;
		e.relation = "rationale_for";
		e.source_file = f.rel;
		e.source_location = loc(line);
		f.local.edges.push_back(std::move(e));
	}

	bool docstring(TSNode body, std::string& out, int& line) {
		if (is_null(body)) return false;
		uint32_t count = ts_node_child_count(body);
		for (uint32_t i = 0; i < count; ++i) {
			TSNode c = ts_node_child(body, i);
			if (!ts_node_is_named(c)) continue;
			if (type_of(c) == "comment") continue;
			if (type_of(c) == "expression_statement") {
				uint32_t k = ts_node_child_count(c);
				for (uint32_t j = 0; j < k; ++j) {
					TSNode s = ts_node_child(c, j);
					if (type_of(s) == "string" || type_of(s) == "concatenated_string") {
						std::string t = text(s);
						auto strip_chars = [](std::string& x, std::string_view chars) {
							size_t b = x.find_first_not_of(chars);
							if (b == std::string::npos) { x.clear(); return; }
							size_t e = x.find_last_not_of(chars);
							x = x.substr(b, e - b + 1);
						};
						strip_chars(t, "\"'");
						strip_chars(t, " \t\n\r\f\v");
						if (u8len(t) > 20) {
							out = t;
							line = line_of(c);
							return true;
						}
					}
				}
			}
			break;
		}
		return false;
	}

	void python_rationale(TSNode root) {
		std::string head(src.substr(0, std::min<size_t>(2048, src.size())));
		bool generated = head.find("DO NOT EDIT") != std::string::npos || head.find("@generated") != std::string::npos ||
			head.find("Generated by the protocol buffer") != std::string::npos ||
			(head.find("class Migration(migrations.Migration)") != std::string::npos && head.find("operations") != std::string::npos);
		std::string ds;
		int line = 0;
		if (!generated && docstring(root, ds, line)) add_rationale(ds, line, f.file_id);
		std::function<void(TSNode, const std::string&)> rec = [&](TSNode n, const std::string& parent) {
			auto t = type_of(n);
			if (t == "class_definition" || t == "function_definition") {
				TSNode name = field(n, "name");
				TSNode body = field(n, "body");
				if (!is_null(name) && !is_null(body)) {
					std::string nid = parent != f.file_id ? make_id({ parent, text(name) }) : make_id({ f.stem, text(name) });
					if (docstring(body, ds, line)) add_rationale(ds, line, nid);
					if (t == "class_definition") each_named(body, [&](TSNode c) { rec(c, nid); });
				}
				return;
			}
			each_named(n, [&](TSNode c) { rec(c, parent); });
		};
		rec(root, f.file_id);
		static const char* prefixes[] = { "# NOTE:", "# IMPORTANT:", "# HACK:", "# WHY:", "# RATIONALE:", "# TODO:", "# FIXME:" };
		comment_rationale(prefixes, std::size(prefixes), false);
	}

	void comment_rationale(const char* const* prefixes, size_t count, bool js) {
		size_t pos = 0;
		int lineno = 0;
		while (pos <= src.size()) {
			size_t nl = src.find('\n', pos);
			std::string_view ln = src.substr(pos, nl == std::string_view::npos ? std::string_view::npos : nl - pos);
			++lineno;
			size_t b = ln.find_first_not_of(" \t\r\f\v");
			if (b != std::string_view::npos) {
				size_t e = ln.find_last_not_of(" \t\r\f\v");
				std::string stripped(ln.substr(b, e - b + 1));
				for (size_t i = 0; i < count; ++i) {
					if (stripped.rfind(prefixes[i], 0) == 0) {
						if (js) {
							size_t k = stripped.find_first_not_of("/* ");
							stripped = k == std::string::npos ? std::string() : stripped.substr(k);
						}
						add_rationale(stripped, lineno, f.file_id);
						break;
					}
				}
			}
			if (nl == std::string_view::npos) break;
			pos = nl + 1;
		}
	}

	// Python: the identifiers each top-level definition reads (for graphify's `uses` edges)
	void python_name_uses(TSNode root) {
		each_named(root, [&](TSNode def) {
			if (type_of(def) == "decorated_definition") def = field(def, "definition");
			auto t = type_of(def);
			if (t != "class_definition" && t != "function_definition") return;
			std::string name = text(field(def, "name"));
			std::string owner = t == "class_definition" ? f.top_classes[name] : f.top_functions[name];
			if (owner.empty()) return;
			std::vector<FileFacts::NameUse> uses;
			std::unordered_map<std::string, size_t> got;
			std::vector<TSNode> stack{ def };
			while (!stack.empty()) {
				TSNode n = stack.back();
				stack.pop_back();
				auto nt = type_of(n);
				if (nt == "import_statement" || nt == "import_from_statement") continue;
				if (nt == "identifier") {
					TSNode parent = ts_node_parent(n);
					bool callee = !is_null(parent) && type_of(parent) == "call" && ts_node_eq(field(parent, "function"), n);
					bool def_name = ts_node_eq(n, field(def, "name"));
					if (!def_name) {
						std::string id = text(n);
						auto [it, fresh] = got.emplace(id, uses.size());
						if (fresh) uses.push_back({ id, line_of(n), !callee });
						else if (!callee) uses[it->second].non_call = true;
					}
				}
				uint32_t count = ts_node_named_child_count(n);
				for (uint32_t k = count; k-- > 0;) stack.push_back(nth(n, k));
			}
			if (!uses.empty()) f.name_uses.emplace_back(owner, std::move(uses));
		});
	}

	// ---- in-file resolution of the facts (what graphify's walk emits as EXTRACTED) ----

	std::string member_of(const std::string& cls, const std::string& name) const {
		auto it = f.members.find(cls);
		if (it == f.members.end()) return {};
		auto m = it->second.find(name);
		return m == it->second.end() ? std::string() : m->second;
	}
	std::string constructor_of(const std::string& cls, const std::string& class_name) const {
		static const char* names[] = { "__init__", "constructor", "__construct", "initialize", "new" };
		for (auto* n : names) {
			std::string m = member_of(cls, n);
			if (!m.empty()) return m;
		}
		std::string m = member_of(cls, class_name);
		return m.empty() ? cls : m;
	}

	void resolve_local() {
		// bases and type references to a class of this file
		std::vector<NameRef> rest;
		for (auto& r : f.refs) {
			std::string target;
			if (r.qualifier.empty() || (lang == Lang::Cpp && r.relation != "references") || lang == Lang::Python) {
				auto it = f.top_classes.find(r.name);
				if (it != f.top_classes.end()) target = it->second;
			}
			if (!target.empty() && target != r.source) {
				const char* relation = r.relation == "references" ? "references" : r.relation == rel::Implements ? rel::Implements : rel::Inherits;
				if (r.relation == "base" || r.relation == "kotlin_base") {
					auto k = f.class_kind.find(target);
					bool iface = k != f.class_kind.end() && k->second == "interface";
					relation = iface ? rel::Implements : rel::Inherits;
				}
				add_edge(r.source, target, relation, r.line, r.context.c_str());
				continue;
			}
			rest.push_back(std::move(r));
		}
		f.refs = std::move(rest);
		// variable types by scope
		std::unordered_map<std::string, std::unordered_map<std::string, std::string>> var_types;
		for (auto& v : f.vars) var_types[v.scope].emplace(v.var, v.type);
		std::vector<CallFact> left;
		for (auto& c : f.calls) {
			std::string target;
			const char* confidence = conf::Extracted;
			double score = 1.0;
			bool implicit_this = lang == Lang::Java || lang == Lang::CSharp || lang == Lang::Cpp || lang == Lang::Kotlin ||
				lang == Lang::Ruby;
			std::string cls = c.caller_class;
			if (cls.empty() && !c.owner_name.empty()) {
				auto it = f.top_classes.find(c.owner_name);
				if (it != f.top_classes.end()) cls = it->second;
			}
			if (c.is_new) {
				auto it = f.top_classes.find(c.name);
				if (it != f.top_classes.end()) target = constructor_of(it->second, c.name), score = 1.0;
			} else if (c.receiver.empty()) {
				for (std::string scope = c.caller; target.empty() && !scope.empty();) {
					target = member_of(scope, c.name);
					auto p = nested_parent.find(scope);
					scope = p == nested_parent.end() ? std::string() : p->second;
				}
				if (target.empty() && !cls.empty() && implicit_this) target = member_of(cls, c.name);
				if (target.empty()) {
					auto it = f.top_functions.find(c.name);
					if (it != f.top_functions.end()) target = it->second;
				}
				if (target.empty() && (lang == Lang::Python || lang == Lang::Kotlin || lang == Lang::Cpp || lang == Lang::Rust)) {
					auto it = f.top_classes.find(c.name);
					if (it != f.top_classes.end()) target = constructor_of(it->second, c.name);
				}
			} else if (is_self(c.receiver, c.caller) && !cls.empty()) {
				target = member_of(cls, c.name);
			} else {
				auto it = f.top_classes.find(last_segment(c.receiver));
				if (it != f.top_classes.end() && c.receiver.find_first_of("()") == std::string::npos) {
					target = member_of(it->second, c.name);
				} else {
					std::string vtype;
					for (const std::string& scope : { c.caller, cls }) {
						auto vs = var_types.find(scope);
						if (vs == var_types.end() || !vtype.empty()) continue;
						auto v = vs->second.find(c.receiver);
						if (v != vs->second.end()) vtype = v->second;
					}
					if (!vtype.empty()) {
						{
							auto k = f.top_classes.find(vtype);
							if (k != f.top_classes.end()) {
								target = member_of(k->second, c.name);
								confidence = conf::Inferred;
								score = 0.85;
							}
						}
					}
				}
			}
			if (!target.empty()) {
				add_edge(c.caller, target, rel::Calls, c.line, "call", confidence, score);
				continue;
			}
			left.push_back(std::move(c));
		}
		f.calls = std::move(left);
	}
};

// graphify/extractors/markdown.py, its structure: the page, its ATX headings nested by level
// (`contains`), and the links to other documents ([t](x.md), [[x]]: `references` from the page) and
// to source files (`references` from the heading that cites them). Fenced code is skipped.
void extract_markdown(FileFacts& f, const std::string& src) {
	std::unordered_set<std::string> seen{ f.file_id };
	std::set<std::string> linked;
	std::vector<std::pair<int, std::string>> stack; // (level, heading id)
	std::string dir = f.rel.rfind('/') == std::string::npos ? std::string() : f.rel.substr(0, f.rel.rfind('/'));
	auto add_edge = [&](const std::string& s, const std::string& t, const char* relation, int line, const char* context) {
		Edge e;
		e.source = s;
		e.target = t;
		e.relation = relation;
		e.source_file = f.rel;
		e.source_location = loc(line);
		e.context = context;
		f.local.edges.push_back(std::move(e));
	};
	auto link = [&](std::string target, int line, const std::string& owner, bool wikilink) {
		size_t hash = target.find('#');
		if (hash != std::string::npos) target = target.substr(0, hash);
		size_t q = target.find('?');
		if (q != std::string::npos) target = target.substr(0, q);
		if (target.empty() || target.find("://") != std::string::npos || target.rfind("mailto:", 0) == 0) return;
		size_t bar = target.find('|');
		if (wikilink && bar != std::string::npos) target = target.substr(0, bar);
		if (wikilink && target.find('.') == std::string::npos) target += ".md";
		// the link as written, relative to the document; resolve.cpp matches it against the corpus
		ImportFact imp;
		imp.module = target;
		imp.line = line;
		imp.alias = owner;        // the heading (or page) that cites it
		imp.wildcard = wikilink;  // wikilinks may name a note anywhere in the vault
		if (linked.insert(owner + "\n" + target).second) f.imports.push_back(std::move(imp));
	};
	auto scan_links = [&](std::string_view text, int line, const std::string& owner) {
		for (size_t i = 0; i < text.size(); ++i) {
			if (text[i] == '[' && i + 1 < text.size() && text[i + 1] == '[') {
				size_t close = text.find("]]", i + 2);
				if (close == std::string_view::npos) break;
				link(std::string(text.substr(i + 2, close - i - 2)), line, owner, true);
				i = close + 1;
			} else if (text[i] == ']' && i + 1 < text.size() && text[i + 1] == '(') {
				size_t close = text.find(')', i + 2);
				if (close == std::string_view::npos) break;
				std::string target(text.substr(i + 2, close - i - 2));
				size_t sp = target.find(' ');
				if (sp != std::string::npos) target = target.substr(0, sp); // [t](x.md "title")
				if (!target.empty() && target.front() == '<' && target.back() == '>') target = target.substr(1, target.size() - 2);
				link(target, line, owner, false);
				i = close;
			}
		}
	};
	bool fence = false;
	int lineno = 0;
	size_t pos = 0;
	bool frontmatter = src.rfind("---\n", 0) == 0;
	while (pos < src.size()) {
		size_t nl = src.find('\n', pos);
		std::string_view ln(src.data() + pos, (nl == std::string::npos ? src.size() : nl) - pos);
		pos = nl == std::string::npos ? src.size() : nl + 1;
		++lineno;
		if (!ln.empty() && ln.back() == '\r') ln.remove_suffix(1);
		if (frontmatter) {
			if (lineno > 1 && (ln == "---" || ln == "...")) frontmatter = false;
			continue;
		}
		std::string_view t = ln;
		while (!t.empty() && (t.front() == ' ' || t.front() == '\t')) t.remove_prefix(1);
		if (t.rfind("```", 0) == 0 || t.rfind("~~~", 0) == 0) { fence = !fence; continue; }
		if (fence) continue;
		size_t indent = ln.size() - t.size();
		size_t level = 0;
		while (level < t.size() && t[level] == '#') ++level;
		if (indent < 4 && level >= 1 && level <= 6 && (level == t.size() || t[level] == ' ' || t[level] == '\t')) {
			std::string title(t.substr(level));
			// trim, then graphify's closing-hashes rule (" ##" at the end)
			auto trim = [](std::string& x) {
				size_t b = x.find_first_not_of(" \t");
				size_t e = x.find_last_not_of(" \t");
				x = b == std::string::npos ? std::string() : x.substr(b, e - b + 1);
			};
			trim(title);
			size_t k = title.size();
			while (k > 0 && title[k - 1] == '#') --k;
			if (k < title.size() && (k == 0 || title[k - 1] == ' ' || title[k - 1] == '\t')) {
				title = title.substr(0, k);
				trim(title);
			}
			if (title.empty()) continue;
			std::string id = make_id({ f.stem, title });
			if (seen.count(id)) id = make_id({ f.stem, title, std::to_string(lineno) });
			if (seen.insert(id).second) {
				Node n;
				n.id = id;
				n.label = title;
				n.file_type = "document";
				n.source_file = f.rel;
				n.source_location = loc(lineno);
				n.line = n.end_line = lineno;
				n.kind = "heading";
				n.language = "markdown";
				f.local.nodes.push_back(std::move(n));
			}
			while (!stack.empty() && stack.back().first >= static_cast<int>(level)) stack.pop_back();
			add_edge(stack.empty() ? f.file_id : stack.back().second, id, rel::Contains, lineno, "");
			stack.emplace_back(static_cast<int>(level), id);
			scan_links(title, lineno, id);
			continue;
		}
		scan_links(ln, lineno, stack.empty() ? f.file_id : stack.back().second);
	}
	(void)dir;
}

bool looks_like_cpp_header(std::string_view text) {
	std::string_view head = text.substr(0, std::min<size_t>(text.size(), 64 * 1024));
	for (std::string_view marker : { "class ", "namespace ", "template<", "template <", "public:", "private:", "::", "#include <string>",
			 "#include <vector>", "std::" })
		if (head.find(marker) != std::string_view::npos) return true;
	return false;
}

} // namespace

FileFacts extract_facts(std::string_view rel, Lang lang, std::string_view text, std::string_view root_name) {
	FileFacts f;
	f.rel = std::string(rel);
	f.stem = file_stem(rel);
	if (lang == Lang::C) {
		std::string ext = f.rel.substr(f.stem.size());
		if ((ext == ".h" || ext == ".H") && looks_like_cpp_header(text)) lang = Lang::Cpp;
	}
	f.lang = lang;
	const TSLanguage* language = ts_language(lang);
	// graphify's file node id is make_id(str(path)) re-derived from the relative stem (#502)
	f.file_id = make_id({ f.stem });
	std::string source;
	if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF && static_cast<unsigned char>(text[1]) == 0xBB &&
		static_cast<unsigned char>(text[2]) == 0xBF)
		text.remove_prefix(3);
	source.assign(text);
	if (lang == Lang::Cpp || lang == Lang::C) {
		std::string clean;
		clean.reserve(source.size());
		for (size_t i = 0; i < source.size(); ++i)
			if (!(source[i] == '\r' && i + 1 < source.size() && source[i + 1] == '\n')) clean += source[i];
		source.swap(clean);
	}
	if (!source.empty() && source.back() != '\n') source += '\n';

	size_t slash = f.rel.rfind('/');
	std::string base = slash == std::string::npos ? f.rel : f.rel.substr(slash + 1);
	{
		Node n;
		n.id = f.file_id;
		n.label = base;
		n.source_file = f.rel;
		n.source_location = "L1";
		n.line = 1;
		n.kind = "file";
		n.language = lang_name(lang);
		if (is_test_path(f.rel)) n.kind = "file";
		f.local.nodes.push_back(std::move(n));
	}
	if (lang == Lang::Markdown) {
		f.local.nodes.front().file_type = "document";
		f.local.nodes.front().end_line = 1 + static_cast<int>(std::count(source.begin(), source.end(), '\n'));
		extract_markdown(f, source);
		return f;
	}
	if (!language) {
		f.failed = true;
		return f;
	}
	TSParser* parser = ts_parser_new();
	if (!ts_parser_set_language(parser, language)) {
		ts_parser_delete(parser);
		f.failed = true;
		f.local.failed_sources.push_back(f.rel);
		return f;
	}
	TSTree* tree = ts_parser_parse_string(parser, nullptr, source.data(), static_cast<uint32_t>(source.size()));
	if (!tree) {
		ts_parser_delete(parser);
		f.failed = true;
		f.local.failed_sources.push_back(f.rel);
		return f;
	}
	TSNode root = ts_tree_root_node(tree);
	f.local.nodes.front().end_line = end_line_of(root);
	Walker w(source, lang, f, root_name);
	w.seen.insert(f.file_id);
	w.walk(root, "");
	if (lang == Lang::Bash) w.bash_entry(root);
	w.call_pass();
	if (lang == Lang::Python) {
		w.python_rationale(root);
		w.python_name_uses(root);
	} else if (lang == Lang::JavaScript || lang == Lang::TypeScript || lang == Lang::Tsx) {
		static const char* prefixes[] = { "// NOTE:", "// IMPORTANT:", "// HACK:", "// WHY:", "// RATIONALE:", "// TODO:", "// FIXME:",
			"* NOTE:", "* IMPORTANT:", "* HACK:", "* WHY:", "* RATIONALE:", "* TODO:", "* FIXME:" };
		w.comment_rationale(prefixes, std::size(prefixes), true);
	}
	// the Go-method markers only told resolve.cpp nothing; drop them
	f.out_of_class_methods.erase(std::remove_if(f.out_of_class_methods.begin(), f.out_of_class_methods.end(),
									 [](auto& m) { return std::get<0>(m).empty(); }),
		f.out_of_class_methods.end());
	w.resolve_local();
	ts_tree_delete(tree);
	ts_parser_delete(parser);
	return f;
}

Extraction extract_file(std::string_view rel, std::string_view language, std::string_view text) {
	Lang lang = lang_from_name(language);
	if (lang == Lang::None) lang = lang_from_name(language_of(rel));
	FileFacts f = extract_facts(rel, lang, text);
	return std::move(f.local);
}

} // namespace ed::graph
