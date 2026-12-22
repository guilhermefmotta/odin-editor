// VS Code color themes -> the editor's theme palette (core/theme_xml). Pure and unit-tested; used by
// Settings › Appearance (Browse VS Code Themes…, Import Theme File…) and by scripts/gen_themes.py
// through tests' odin-theme-convert tool (the bundled themes: scripts/vscode_themes.json).
//
// A theme JSON is JSONC (comments, trailing commas) with "type" (dark / light / hc / hcLight),
// "colors" (the workbench's: editor.background, sideBar.background, focusBorder…), "tokenColors"
// (TextMate rules: a scope selector list -> settings.foreground; or the path of another file),
// "semanticTokenColors" and "include" (a base theme, merged under it). The editor's palette is
// derived from the workbench colors with fallbacks from background / foreground / accent; every
// syntax key (Keyword, Type, Function…) takes the foreground of the TextMate rule that best matches
// representative scopes of it (the longest matching selector prefix wins, a later rule on a tie, as
// TextMate does), then semanticTokenColors when given. Text and accents are nudged until they read
// on their surface (WCAG contrast ratios: 4.5 body text, 3 accents and syntax, 2.4 comments).
// The shapes (metrics, radii, materials) are never taken from the theme: only colors.
#pragma once

#include "core/json.hpp"
#include "core/theme_xml.hpp"

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ed::vscode_theme {

// JSONC -> JSON (comments and trailing commas dropped, strings kept); nullopt when still not JSON
std::optional<Json> parse_jsonc(std::string_view text);

// ---------------------------------------------------------------------------
//  colors
// ---------------------------------------------------------------------------
struct Color {
	float r = 0, g = 0, b = 0, a = 1;
};
// "#RGB", "#RGBA", "#RRGGBB", "#RRGGBBAA" (case-insensitive); nullopt otherwise
std::optional<Color> parse_color(std::string_view text);
std::string hex(Color c);                 // "#RRGGBB", or "#RRGGBBAA" when not opaque
Color over(Color top, Color bottom);      // `top` composited over an opaque `bottom` (opaque)
Color mix(Color a, Color b, float t);
double luminance(Color c);                // WCAG relative luminance (alpha ignored)
double contrast(Color a, Color b);        // WCAG contrast ratio 1..21
// `c` moved toward white or black (whichever its background asks) until it reaches `ratio` on `bg`
Color ensure_contrast(Color c, Color bg, double ratio);

// ---------------------------------------------------------------------------
//  a theme file, its includes resolved
// ---------------------------------------------------------------------------
struct Rule {
	std::vector<std::string> selectors; // "keyword.control", "source.js string" (a descendant selector)
	std::string foreground;             // as written ("" none)
};
struct Theme {
	std::string name;       // its "name" ("" none)
	std::string type;       // "dark", "light", "hc", "hcLight", "" unknown
	std::vector<std::pair<std::string, std::string>> colors; // workbench key -> color (later wins)
	std::vector<Rule> rules;                                 // tokenColors, the base's first
	std::vector<std::pair<std::string, std::string>> semantic; // semanticTokenColors: selector -> foreground
	bool semantic_highlighting = false;
	std::string color(std::string_view key) const; // "" when absent / null
};

// reads a file relative to the archive / folder the theme came from ("themes/base.json"); nullopt missing
using Loader = std::function<std::optional<std::string>(const std::string& path)>;
// `path`: the theme's own path for its relative includes ("themes/dark.json")
std::optional<Theme> load(std::string_view text, const std::string& path, const Loader& loader, std::string* error = nullptr);
// "themes/dark.json" + "./base/x.json" -> "themes/base/x.json" ('..' handled, never above the root)
std::string join(const std::string& from_file, const std::string& relative);

// the foreground of the rule that best matches `scope` ("" none): TextMate's prefix matching
// ("keyword" matches "keyword.control.flow"), the most specific selector first, later rules on a
// tie; a descendant selector counts only under a language ("source.cpp keyword", by its last scope,
// behind every plain selector): one under another context ("comment.block.documentation markup")
// says nothing of the lone scope
std::string match_scope(const Theme& theme, std::string_view scope);

// ---------------------------------------------------------------------------
//  -> the editor's palette
// ---------------------------------------------------------------------------
struct Meta {
	std::string name;       // the editor's theme id ("" from the title)
	std::string title;      // "" the theme's "name" / its label
	std::string author;     // the publisher / author ("enkia")
	std::string license;    // "MIT"
	std::string source;     // where it came from (a URL, "open-vsx:enkia.tokyo-night")
	std::string ui_theme;   // package.json's uiTheme ("vs", "vs-dark", "hc-black", "hc-light"): the type when the file has none
};
theme_xml::Palette convert(const Theme& theme, const Meta& meta);

// "Tokyo Night Storm" -> "TokyoNightStorm" (letters and digits; accents folded: "Rosé" -> "Rose")
std::string id_from_title(std::string_view title);

// ---------------------------------------------------------------------------
//  a VS Code extension (its package.json): the themes it contributes
// ---------------------------------------------------------------------------
struct Contributed {
	std::string label;    // "%themeLabel%" resolved from package.nls.json
	std::string ui_theme; // "vs", "vs-dark", "hc-black", "hc-light"
	std::string path;     // relative to the extension folder, normalized ("themes/x.json")
};
struct Extension {
	std::string name, display_name, publisher, version, license, description, repository;
	std::vector<Contributed> themes;
};
// package.json (+ package.nls.json, may be empty) -> the extension; nullopt when not a package.json
std::optional<Extension> read_extension(std::string_view package_json, std::string_view nls_json = {});

} // namespace ed::vscode_theme
