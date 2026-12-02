// From what the page said about an element (browser/picker) to files of the workspace: a reported
// file found under a root (its line located in the template when the framework gave none), an
// Angular component found by its selector / class (then its templateUrl and styleUrls, and the
// element's line in the template), and, when nothing else worked, a search of the templates for
// the element's text or classes. The workspace is reached through WorkspaceIo (the editor: each
// root's Host, local or remote; the tests: the disk), so this is pure logic.
#pragma once

#include "browser/picker.hpp"

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace ed::browser {

struct WorkspaceHit {
	std::string path; // absolute (the root's path + the relative one)
	int line = 0;     // 1-based
	std::string preview;
};

struct WorkspaceIo {
	// matches of `query` (a regex when `regex`) in the files of `root` matching `include` (globs);
	// callbacks may come on any thread
	std::function<void(const std::string& root, const std::string& query, bool regex, const std::string& include,
		std::function<void(std::vector<WorkspaceHit>)> done)>
		search;
	// a file's text, nullopt when it is not there
	std::function<void(const std::string& path, std::function<void(std::optional<std::string>)> done)> read;
};

// the templates / components the text fallback searches
inline constexpr const char* kTemplateGlobs = "*.html, *.htm, *.tsx, *.jsx, *.vue, *.svelte, *.astro, *.ts, *.js, *.php, *.erb, *.hbs, *.cshtml, *.razor, *.twig, *.jinja, *.j2";

// `done` gets the candidates, the ones found in the workspace (resolved, absolute paths) first
void resolve_sources(const PickedElement& element, std::vector<SourceCandidate> candidates, std::vector<std::string> roots, WorkspaceIo io,
	std::function<void(std::vector<SourceCandidate>)> done);

// the folder of a path and a relative path joined ('/' separators, ".." / "." folded)
std::string join_relative(const std::string& dir, const std::string& relative);
std::string parent_dir(const std::string& path);

} // namespace ed::browser
