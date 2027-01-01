// Internal to the code graph's extraction (extract.cpp, resolve.cpp): the per-file facts the
// corpus pass resolves, and graphify's LanguageConfig table (graphify/extract.py, _*_CONFIG).
#pragma once

#include "graph/graph.hpp"

#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

struct TSLanguage;

namespace ed::graph {

// Markdown: graphify's structural document pass (extractors/markdown.py: headings, links), no tree-sitter
enum class Lang { None, Python, JavaScript, TypeScript, Tsx, Go, Rust, C, Cpp, Java, CSharp, Ruby, Php, Bash, Kotlin, Markdown };

Lang lang_from_name(std::string_view name);
const char* lang_name(Lang lang);
const TSLanguage* ts_language(Lang lang);

// graphify's LanguageConfig (only the fields its generic extractor reads for these languages)
struct LangConfig {
	Lang lang = Lang::None;
	std::set<std::string, std::less<>> class_types, function_types, import_types, call_types;
	std::string call_function_field = "function";
	std::set<std::string, std::less<>> call_accessor_types;
	std::string call_accessor_field = "attribute";
	std::string call_object_field;
	std::vector<std::string> name_fallback_child_types, body_fallback_child_types;
	std::set<std::string, std::less<>> boundary_types;
	bool function_label_parens = true;
};
const LangConfig& lang_config(Lang lang);

// An import as written ("from .models import User as U" -> module ".models", names {User, U})
struct ImportFact {
	std::string module;              // the raw module / path / FQN
	std::vector<std::pair<std::string, std::string>> names; // (imported, local); empty = whole module
	std::string alias;               // `import x.y as z` / `import * as z` / Go package alias
	bool wildcard = false;
	bool reexport = false;           // JS `export ... from`, Python package __init__ re-export
	bool system = false;             // C/C++ <...> include
	bool is_default = false;         // JS default import (names[0].second is the local)
	int line = 0;
};

// A call whose target the file alone cannot name
struct CallFact {
	std::string caller;              // node id of the calling function / method / script entry
	std::string caller_class;        // the enclosing class id ("" for a free function)
	std::string owner_name;          // C++ `Square::area` / Rust impl of a type elsewhere: "Square"
	std::string name;                // callee name ("inc", "Clean", "Counter")
	std::string receiver;            // receiver text ("c", "util", "self", "Util"), "" for a bare call
	bool is_new = false;             // `new X()` / Java `new X()` / JSX element / Go composite
	int line = 0;
};

// A base class / interface / type reference written by name
struct NameRef {
	std::string source;              // node id
	std::string name;                // as written (last segment for qualified names)
	std::string qualifier;           // "geo", "util", "App\\Models" ("" when bare)
	std::string relation;            // inherits | implements | references
	std::string context;             // parameter_type | return_type | type | "" ...
	int line = 0;
};

// A local variable's type the call pass infers (`c = new Counter()`, `s: Shape`, `st := &util.Store{}`)
struct VarType {
	std::string scope;               // function node id
	std::string var;
	std::string type;                // type name (last segment)
	std::string qualifier;           // package / module alias ("util"), "" when bare
};

struct FileFacts {
	std::string rel;                 // relative path, '/' separators
	std::string stem;                // rel without its extension
	Lang lang = Lang::None;
	std::string file_id;             // the file node's id
	std::string package;             // Go package path / Java, Kotlin package / C# namespace
	Extraction local;                // nodes and EXTRACTED edges the file alone proves
	std::vector<ImportFact> imports;
	std::vector<CallFact> calls;
	std::vector<NameRef> refs;
	std::vector<VarType> vars;
	// names this file defines at top level (name -> id) and per class (class id -> name -> id)
	std::unordered_map<std::string, std::string> top_functions, top_classes;
	std::unordered_map<std::string, std::unordered_map<std::string, std::string>> members;
	std::unordered_map<std::string, std::string> class_kind; // class id -> class|interface|struct|enum|trait
	std::vector<std::pair<std::string, std::string>> class_bases; // (class id, base name) as written
	// Python: identifiers each outermost definition reads (owner id -> (name, first line, read other
	// than as a callee)); a class counts when called (constructed), a function only when read
	struct NameUse { std::string name; int line = 0; bool non_call = false; };
	std::vector<std::pair<std::string, std::vector<NameUse>>> name_uses;
	// C++ out-of-class definitions `Square::area` -> (class name, method id, line)
	std::vector<std::tuple<std::string, std::string, int>> out_of_class_methods;
	// C++ members declared/defined with no parameters -> their signature ("" = not comparable): graphify
	// folds such a declaration and its definition only when both signatures are equal
	std::unordered_map<std::string, std::string> zero_args;
	std::unordered_map<std::string, std::string> cpp_qualified; // C++ type node id -> "ns::Outer::Name"
	std::unordered_set<std::string> cpp_forward;                 // C++ forward-declared class node ids
	bool failed = false;
};

// One file, no disk access: every fact its text gives
// `root_name`: the scan root's folder name (graphify names Go packages at the root after it)
FileFacts extract_facts(std::string_view rel, Lang lang, std::string_view text, std::string_view root_name = {});

// The corpus pass (resolve.cpp): merges files, disambiguates colliding ids, resolves imports,
// calls, bases and type references across files, adds Odin's test edges
Extraction resolve_corpus(std::vector<FileFacts>& files, const std::filesystem::path& root);

// helpers shared by extract.cpp and resolve.cpp
std::string file_stem(std::string_view rel);
std::string loc(int line);          // "L12"
bool is_test_path(std::string_view rel);
std::string sha1_hex(std::string_view data);

} // namespace ed::graph
