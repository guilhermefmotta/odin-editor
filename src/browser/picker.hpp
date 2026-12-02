// The element picker's model (pure: no Raven, no socket): what the page helper reports about an
// element (its ancestors, styles, box, and what the framework knows of its source), the CSS
// selector made from it, the source candidates (Angular / React / Vue / Svelte / data-*
// attributes), the template line it is written at, source maps (a stack's bundled location back
// to the file), and the markdown the Claude composer attaches.
#pragma once

#include "core/json.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ed::browser {

// one element of the chain from the picked one up to <html>
struct NodeStep {
	std::string tag;                 // lower case
	std::string id;
	std::vector<std::string> classes;
	std::vector<std::pair<std::string, std::string>> attrs; // data-testid, name, role, aria-label, type...
	int nth = 1;                     // position among the siblings of the same tag (1-based)
	int same = 1;                    // siblings of the same tag (itself included)
	bool id_unique = false;          // document.querySelectorAll('#id').length === 1
	bool testid_unique = false;      // its test id attribute is unique in the document
};

// what a framework says about where an element comes from
struct FrameworkInfo {
	std::string framework;           // "angular", "react", "vue", "svelte", "attribute"
	std::string component;           // the class / function / component name
	std::string selector;            // Angular: the component's selector ("app-orders")
	std::string file;                // as reported (webpack://, /src/..., an absolute path)
	int line = 0, column = 0;
	std::string stack;               // React 19: the element's creation stack (bundled URLs)
	bool owner = false;              // the component whose template holds the element (not the element's own)
	std::vector<std::pair<std::string, std::string>> inputs; // Angular: the component's inputs (name, value)
	std::string template_url, style_urls; // Angular: what the component's metadata names, when the page knows it
};

struct Rect {
	double x = 0, y = 0, width = 0, height = 0;
};

struct PickedElement {
	std::string url, title;
	std::vector<NodeStep> chain;     // [0] the element, then its parents
	std::string text;                // its visible text, trimmed (at most ~120 characters)
	std::string outer_html;          // trimmed
	std::vector<std::pair<std::string, std::string>> styles; // the computed styles that matter
	Rect rect;                       // in the viewport (CSS pixels)
	double scroll_x = 0, scroll_y = 0, device_pixel_ratio = 1;
	std::vector<FrameworkInfo> frameworks;
	std::string selector;            // set by the pipeline (build_selector, checked in the page)
	std::string screenshot_png;      // the element's picture (bytes), may be empty
};

// the page helper's JSON value -> the element (nullopt: not the helper's shape)
std::optional<PickedElement> parse_element(const Json& value);

// a class name that is no good in a selector (generated: Angular's ng-*, CSS modules' hashes,
// styled-components / emotion, Tailwind arbitrary values)
bool generated_class(std::string_view name);
// an id that is no good either (React's :r1:, ember123, numbers)
bool generated_id(std::string_view id);
// a short, stable selector: #id, [data-testid], else a path of tag.class:nth-of-type steps from the
// nearest anchor (a unique id, a custom element) down
std::string build_selector(const std::vector<NodeStep>& chain);
// the exact path from <body> (tag:nth-of-type steps): the fallback when the short one is not unique
std::string full_path_selector(const std::vector<NodeStep>& chain);
// "<h1.title>" ("<app-orders>", "<button#save>")
std::string element_label(const NodeStep& step);

// ---- where it is written ----

struct SourceCandidate {
	std::string framework;   // as FrameworkInfo, or "text" / "class" (a search of the workspace)
	std::string component;
	std::string selector;    // Angular: the component's selector (to find it in the workspace)
	std::string file;        // normalized: relative to the project ("src/app/x.ts") or absolute
	int line = 0, column = 0;
	double confidence = 0.0; // 0..1
	std::string why;         // "React _debugSource", "Angular component OrdersComponent (template)"
	bool resolved = false;   // `file` is a path of the workspace (absolute editor path)
};

// "webpack://app/./src/x.tsx" "file:///abs" "http://localhost:5173/src/x.tsx?t=1" "/@fs/abs" -> the path
std::string normalize_source_path(std::string_view reported);
// the first frame of a stack that is the page's own code: "at Fn (http://localhost:5173/src/App.tsx?t=1:12:5)"
// -> file "src/App.tsx" line 12 column 5 (frames of node_modules / react-dom / chunk-* skipped)
std::optional<SourceCandidate> frame_from_stack(std::string_view stack);
// what the frameworks reported, as candidates (not yet found in the workspace), best first
std::vector<SourceCandidate> source_candidates(const PickedElement& element);

// the 1-based line of `text` (a template / component file) that most likely writes the element:
// its tag opening, scored by its id, classes, test id and text; 0 when none looks like it.
// `from_line` (1-based) narrows to what follows (a Vue file's <template>, an inline template).
int locate_in_template(std::string_view text, const PickedElement& element, int from_line = 1);
// a component file's templateUrl / styleUrl(s) (Angular), relative to the file; empty when inline
std::string template_url_of(std::string_view component_source);
std::vector<std::string> style_urls_of(std::string_view component_source);
// the line where `template:` starts in an Angular component (an inline template), 0 when none
int inline_template_line(std::string_view component_source);

// ---- source maps (v3) ----

class SourceMap {
public:
	struct Position {
		std::string source;
		int line = 0, column = 0; // 1-based line, 0-based column (as the stack's columns, minus one)
	};
	static std::optional<SourceMap> parse(std::string_view json);
	// generated 1-based line, 0-based column -> the original position
	std::optional<Position> lookup(int line, int column) const;
	const std::vector<std::string>& sources() const { return sources_; }

private:
	struct Segment {
		int column = 0, source = -1, line = 0, source_column = 0;
	};
	std::vector<std::string> sources_;
	std::vector<std::vector<Segment>> lines_;
};
// "//# sourceMappingURL=x.js.map" at the end of a script (or a data: URL), "" when none
std::string source_map_url(std::string_view script);
// a map URL relative to the script's URL ("x.js.map" next to "http://h/a/x.js")
std::string resolve_url(std::string_view base, std::string_view relative);

// ---- console and network (what a session's browser saw) ----

struct ConsoleEntry {
	std::string level;   // "error", "warning", "log", "info", "exception"
	std::string text;
	std::string url;     // where it was raised (the bundled script)
	int line = 0, column = 0;
	std::string stack;   // "at f (file:line:col)" lines
	std::string source;  // mapped through the source map: "src/app/x.ts:12:4" (empty when unknown)
	double time = 0;     // seconds (wall clock)
	int page_load = 0;   // which load of the page it belongs to
};
struct NetworkFailure {
	std::string method, url, error; // error: "net::ERR_CONNECTION_REFUSED" or "404 Not Found"
	int status = 0;
	std::string type;               // "XHR", "Fetch", "Script"...
	double time = 0;
	int page_load = 0;
};
// Runtime.consoleAPICalled / Runtime.exceptionThrown / Log.entryAdded params -> an entry
std::optional<ConsoleEntry> console_entry(const std::string& method, const Json& params);
// the markdown a session gets for the recent errors (Send console errors to agent, the chip)
std::string errors_markdown(const std::vector<ConsoleEntry>& console, const std::vector<NetworkFailure>& network, const std::string& page_url);

// ---- what the composer gets ----

// "<h1.title> · orders.component.html:12"
std::string chip_label(const PickedElement& element, const std::vector<SourceCandidate>& candidates);
// the block attached to the next message: the element, its selector, key styles, its source
// candidates (paths shown relative to `project_root` when under it), its HTML
std::string context_markdown(const PickedElement& element, const std::vector<SourceCandidate>& candidates, const std::string& project_root = {});

// the function run on the element (Runtime.callFunctionOn, returnByValue): what parse_element reads
const char* page_helper_js();

} // namespace ed::browser
