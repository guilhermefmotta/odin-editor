// Languages from files (plugins, docs/plans/plugins.md P6): a grammar TOML declares what the
// TextEditor colors (keywords, types, constants, comments, strings, brackets) and which files are
// that language (extensions, exact file names such as "Dockerfile"); it is registered with
// Rlanguage_register at run time and removed again when its plugin is disabled or uninstalled.
// VS Code's language-configuration.json (comments, brackets, quotes) is imported too (B6).
//
// Grammar TOML (every key optional but `name`):
//
//   name = "Dockerfile"                 # the language's name (Raven compares it without case)
//   id = "dockerfile"                   # the manifest's language id (default: name in lower case)
//   extensions = ["dockerfile"]         # with or without the dot
//   filenames = ["Dockerfile", "Containerfile"]
//   keywords = ["FROM", "RUN"]          # or one string of words: "FROM RUN"
//   types = [...]
//   constants = [...]
//   ignore_case = true                  # keywords match in any case
//   nested_comments = false
//   char_literals = false
//   directive = "#"                     # a preprocessor line
//   annotation = "@"
//   brackets = [["{", "}"], ["[", "]"], ["(", ")"]]   # before the tables below
//   [comments]
//   line = "#"
//   block = ["/*", "*/"]
//   [strings]
//   quotes = ["\"", "'"]                # one-line strings
//   multiline = ["\"\"\"", "`"]
//
// Tree-sitter grammars are out of scope for now (later: a `tree_sitter = "<wasm or .so>"` key read by
// the same loader); TextMate grammars likewise. Raven's lexers color by these word lists.
#pragma once

#include "core/json.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ed::langfiles {

namespace fs = std::filesystem;

// A small TOML reader (tables, arrays of tables, dotted and quoted keys, strings of the four kinds,
// numbers, booleans, arrays, inline tables; dates kept as strings) into a Json object. nullopt with
// `error` ("line 3: ...") when the text is not TOML.
std::optional<Json> parse_toml(std::string_view text, std::string* error = nullptr);
// JSON with comments (// and /* */) and trailing commas, as VS Code writes it, made plain JSON
std::string strip_jsonc(std::string_view text);

struct Grammar {
	std::string name, id;
	std::vector<std::string> extensions, filenames;
	std::vector<std::string> keywords, types, constants;
	std::string line_comment, block_comment_start, block_comment_end;
	std::vector<std::string> string_quotes;     // one character each
	std::vector<std::string> multiline_strings; // """, `
	std::string directive, annotation;
	std::vector<std::pair<std::string, std::string>> brackets;
	bool ignore_case = false, nested_comments = false, char_literals = false;
};

std::optional<Grammar> parse_grammar(std::string_view toml, std::string& error);
std::optional<Grammar> grammar_from_json(const Json& table, std::string& error);
// language-configuration.json: comments and brackets (and the quotes of autoClosingPairs) fill what
// the grammar left empty; false with `error` when it is not JSON
bool apply_vscode_configuration(Grammar& grammar, std::string_view json, std::string& error);

// ---- the registry: the UI thread, after Rinit ----

// registers (or replaces, for the same owner and name) a language; the one it hides (a built-in or
// another owner's of the same name) comes back on unregister
bool register_grammar(const std::string& owner, Grammar grammar, std::string& error);
// a plugin's `[contributes] languages` (the manifest's array: { id, extensions, filenames, grammar,
// configuration }, paths relative to `plugin_dir`); the manifest's extensions / filenames are added
// to the grammar's. Returns how many were registered; what failed goes to `errors`.
int register_plugin_languages(const std::string& owner, const fs::path& plugin_dir, const Json& languages, std::vector<std::string>& errors);
// every language of `owner` removed (what they hid restored; a name nobody else had is left empty:
// no extension maps to it, its documents show plain text)
void unregister_owner(const std::string& owner);
// names of the registered languages (of one owner, or all)
std::vector<std::string> registered(const std::string& owner = {});
// a registered grammar by name or id (case-insensitive); null when none
const Grammar* find(std::string_view name_or_id);
// the brackets of a language (a grammar's, or the usual three for others)
std::vector<std::pair<std::string, std::string>> brackets_for(std::string_view language);
// the language of a file: a registered file name ("Dockerfile") first, then Raven's extensions
// (Rlanguage_for_file); null when none. The pointer stays valid until the registry changes.
const char* language_for_path(const fs::path& path);

} // namespace ed::langfiles
