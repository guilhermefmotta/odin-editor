// Snippets as VS Code writes them (a plugin's [contributes] snippets, docs/plans/plugins.md B6): a JSON
// (with comments) object of name -> { prefix, body, description, scope }. The editor has no snippet
// engine of its own, so this is the minimal one: each snippet becomes a palette command ("Snippet:
// For Loop  for") available in the files of its language, and inserting it expands the body ($1,
// ${1:placeholder}, ${1|a,b|}, $0, $TM_FILENAME, ${VAR:default}, escapes), indents its lines like the
// line it goes in and leaves the caret at $0 (else the first placeholder, else the end).
// Pure: unit tested in tests/unit_plugins.cpp.
#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace ed::plugins {

struct Snippet {
	std::string name;        // its key in the file
	std::vector<std::string> prefixes;
	std::string body;        // lines joined with '\n'
	std::string description;
	std::vector<std::string> languages; // VS Code language ids ("" / empty: every language)
};

// a snippets file; `language` the manifest's (else each snippet's `scope`); nullopt-like: empty and
// `error` when it is not a snippets file
std::vector<Snippet> parse_snippets(std::string_view jsonc, std::string_view language, std::string* error = nullptr);

struct Expansion {
	std::string text;
	size_t caret = 0; // byte offset in text
};
// the body expanded; `variable` answers $TM_FILENAME and the like ("" unknown: its default, else nothing)
Expansion expand_snippet(std::string_view body, const std::function<std::string(std::string_view name)>& variable = {});
// every line after the first starts with `indent` (the line the snippet goes in); the caret follows
Expansion indent_snippet(Expansion e, std::string_view indent);

// the snippet's language is the document's: VS Code's id ("cpp", "shellscript", "javascriptreact") against
// the editor's language name ("C++", "Shell") or the file's extension ("cpp", "sh")
bool snippet_language_matches(const std::vector<std::string>& languages, std::string_view editor_language, std::string_view extension);

// the file extensions (no dot) of VS Code's language id ("markdown": md, markdown); empty: not known
std::vector<std::string> language_extensions(std::string_view language);

} // namespace ed::plugins
