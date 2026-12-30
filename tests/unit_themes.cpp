// The VS Code theme converter (src/core/vscode_theme), the theme files it writes (src/core/theme_xml,
// the C++ twin of scripts/gen_themes.py) and the .vsix reader (src/core/zip_read): JSONC, includes,
// TextMate scope precedence, semantic colors, fallbacks, contrast, a .tmTheme, package.json, inflate.
#include "core/json.hpp"
#include "core/theme_xml.hpp"
#include "core/vscode_theme.hpp"
#include "core/zip_read.hpp"

#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>
#include <string>

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(condition)                                                    \
	do {                                                                    \
		++g_checks;                                                         \
		if (!(condition)) {                                                 \
			++g_failures;                                                   \
			std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #condition); \
		}                                                                   \
	} while (0)

using namespace ed;
namespace vt = ed::vscode_theme;

std::string syntax_of(const theme_xml::Palette& p, const std::string& key) {
	for (const auto& [k, v] : p.syntax)
		if (k == key) return v;
	return {};
}

void test_jsonc() {
	const auto j = vt::parse_jsonc("\xEF\xBB\xBF{\n // a comment\n \"a\": \"http://x/*y*/\", /* block\n comment */\n \"b\": [1, 2, 3,],\n \"c\": {\"d\": \"e\\\"//\",},\n}\n");
	CHECK(j && j->is_object());
	CHECK(j && (*j)["a"].as_string() == "http://x/*y*/");
	CHECK(j && (*j)["b"].size() == 3);
	CHECK(j && (*j)["c"]["d"].as_string() == "e\"//");
	CHECK(!vt::parse_jsonc("{ not json"));
}

void test_colors() {
	const auto c3 = vt::parse_color("#fff");
	CHECK(c3 && c3->r == 1.0f && c3->a == 1.0f);
	const auto c8 = vt::parse_color("#11223380");
	CHECK(c8 && vt::hex(*c8) == "#11223380");
	CHECK(vt::hex(*vt::parse_color("#AbCdEf")) == "#ABCDEF");
	CHECK(!vt::parse_color("red"));
	CHECK(!vt::parse_color("#12345"));
	const vt::Color white{ 1, 1, 1, 1 }, black{ 0, 0, 0, 1 };
	CHECK(vt::contrast(white, black) > 20.9 && vt::contrast(white, black) < 21.1);
	const vt::Color bg = *vt::parse_color("#1E1E1E");
	const vt::Color low = *vt::parse_color("#333333");
	CHECK(vt::contrast(low, bg) < 2.0);
	const vt::Color fixed = vt::ensure_contrast(low, bg, 4.5);
	CHECK(vt::contrast(fixed, bg) >= 4.5);
	CHECK(vt::luminance(fixed) > vt::luminance(low)); // lightened on a dark background
	const vt::Color on_light = vt::ensure_contrast(*vt::parse_color("#DDDDDD"), white, 4.5);
	CHECK(vt::contrast(on_light, white) >= 4.5);
	CHECK(vt::hex(vt::over(*vt::parse_color("#FFFFFF80"), black)) == "#808080");
	CHECK(theme_xml::a("#123456", 0.5) == "#12345680");
	CHECK(theme_xml::a("#123456", 0.10) == "#1234561A");
}

void test_join() {
	CHECK(vt::join("themes/dark.json", "./base.json") == "themes/base.json");
	CHECK(vt::join("themes/dark.json", "../shared/x.json") == "shared/x.json");
	CHECK(vt::join("package.json", "./themes/a b.json") == "themes/a b.json");
	CHECK(vt::join("a.json", "../../x.json") == "x.json");
}

void test_include_and_precedence() {
	std::map<std::string, std::string> files = {
		{ "themes/base.json", R"({ "type": "dark", "colors": { "editor.background": "#101010", "editor.foreground": "#C0C0C0", "focusBorder": "#FF0000" },
			"tokenColors": [ { "scope": "keyword", "settings": { "foreground": "#111111" } },
			                 { "scope": ["string", "comment"], "settings": { "foreground": "#999999" } } ] })" },
	};
	const std::string child = R"({ // the child
		"name": "Child", "include": "./base.json",
		"colors": { "focusBorder": "#3388FF", },
		"tokenColors": [
			{ "scope": "keyword.control", "settings": { "foreground": "#CC66FF" } },
			{ "scope": "keyword", "settings": { "foreground": "#222222" } },
			{ "scope": "source.cpp keyword.control.flow", "settings": { "foreground": "#00FF00" } },
			{ "scope": "keyword.control.flow.return", "settings": { "fontStyle": "italic" } },
			{ "scope": "string - comment, entity.name.function", "settings": { "foreground": "#88CC88" } },
			{ "scope": "comment.block.documentation markup, meta.x support.type", "settings": { "foreground": "#FF00FF" } },
			{ "scope": "text.html.basic entity.name.tag", "settings": { "foreground": "#ABCDEF" } },
		],
	})";
	auto loader = [&files](const std::string& p) -> std::optional<std::string> {
		const auto it = files.find(p);
		if (it == files.end()) return std::nullopt;
		return it->second;
	};
	std::string error;
	const auto theme = vt::load(child, "themes/child.json", loader, &error);
	CHECK(theme.has_value());
	if (!theme) return;
	CHECK(theme->name == "Child");
	CHECK(theme->type == "dark");                       // from the base
	CHECK(theme->color("editor.background") == "#101010");
	CHECK(theme->color("focusBorder") == "#3388FF");     // the child wins
	CHECK(theme->rules.size() == 8);                    // base first; a rule without foreground left out
	// the longest selector prefix wins whatever the order
	CHECK(vt::match_scope(*theme, "keyword.control.if") == "#CC66FF");
	// equal specificity: the later rule (the child's "keyword" after the base's)
	CHECK(vt::match_scope(*theme, "keyword.other") == "#222222");
	// a descendant selector under a language ranks behind every plain one...
	CHECK(vt::match_scope(*theme, "keyword.control.flow") == "#CC66FF");
	// ...but is used when nothing plain matches; one under another context never is
	CHECK(vt::match_scope(*theme, "markup.heading") == "");
	CHECK(vt::match_scope(*theme, "entity.name.tag") == "#ABCDEF");
	CHECK(vt::match_scope(*theme, "support.type") == "");
	// a selector never matches a less specific scope
	CHECK(vt::match_scope(*theme, "key") == "");
	CHECK(vt::match_scope(*theme, "keywords") == "");
	CHECK(vt::match_scope(*theme, "string.quoted.double") == "#88CC88"); // the exclusion dropped, a later rule
	CHECK(vt::match_scope(*theme, "comment.line") == "#999999");
	// a missing include is an error
	CHECK(!vt::load(R"({"include": "./nope.json"})", "themes/x.json", loader, &error));
	CHECK(error.find("nope.json") != std::string::npos);
}

void test_convert_full() {
	const std::string text = R"({
		"name": "Sample Night", "type": "dark",
		"colors": {
			"editor.background": "#1A1B26", "editor.foreground": "#A9B1D6",
			"sideBar.background": "#16161E", "activityBar.background": "#16161E", "titleBar.activeBackground": "#16161E",
			"focusBorder": "#545C7E33", "button.background": "#3D59A1", "button.foreground": "#FFFFFF",
			"textLink.foreground": "#7AA2F7", "errorForeground": "#F7768E", "editorWarning.foreground": "#E0AF68",
			"gitDecoration.addedResourceForeground": "#73DACA", "editor.selectionBackground": "#515C7E4D",
			"widget.shadow": "#00000066", "scrollbarSlider.background": "#9CACFF15", "list.hoverBackground": "#13131A"
		},
		"tokenColors": [
			{ "scope": ["comment", "punctuation.definition.comment"], "settings": { "foreground": "#51597D", "fontStyle": "italic" } },
			{ "scope": "keyword", "settings": { "foreground": "#BB9AF7" } },
			{ "scope": "storage.type", "settings": { "foreground": "#BB9AF7" } },
			{ "scope": ["entity.name.type", "support.type"], "settings": { "foreground": "#2AC3DE" } },
			{ "scope": "entity.name.function", "settings": { "foreground": "#7AA2F7" } },
			{ "scope": "variable.parameter", "settings": { "foreground": "#E0AF68" } },
			{ "scope": "string", "settings": { "foreground": "#9ECE6A" } },
			{ "scope": "constant.numeric", "settings": { "foreground": "#FF9E64" } },
			{ "scope": "entity.name.tag", "settings": { "foreground": "#F7768E" } },
			{ "scope": "meta.preprocessor", "settings": { "foreground": "#7DCFFF" } }
		],
		"semanticTokenColors": { "namespace": "#0DB9D7", "parameter.declaration": "#FF0000", "property": { "foreground": "#73DACA" } }
	})";
	const auto theme = vt::load(text, "t.json", {});
	CHECK(theme.has_value());
	if (!theme) return;
	vt::Meta meta;
	meta.author = "someone";
	meta.license = "MIT";
	meta.source = "https://example.com/x";
	const theme_xml::Palette p = vt::convert(*theme, meta);
	CHECK(p.name == "SampleNight");
	CHECK(p.title == "Sample Night");
	CHECK(p.dark);
	CHECK(p.canvas == "#1A1B26");
	CHECK(p.sidebar == "#16161E");
	CHECK(p.window == "#16161E");
	// focusBorder is too faint (alpha 0.2): the next candidate with color, the link's blue
	CHECK(p.accent == "#7AA2F7");
	CHECK(p.red == "#F7768E");
	CHECK(p.amber == "#E0AF68");
	CHECK(p.green == "#73DACA");
	CHECK(p.selection == "#515C7E4D");
	CHECK(p.shadow == "#00000066");
	CHECK(syntax_of(p, "Keyword") == "#BB9AF7");
	CHECK(syntax_of(p, "Type") == "#2AC3DE");
	CHECK(syntax_of(p, "Function") == "#7AA2F7");
	CHECK(syntax_of(p, "Method") == "#7AA2F7");      // matched by its parent scope
	CHECK(syntax_of(p, "String") == "#9ECE6A");
	CHECK(syntax_of(p, "Number") == "#FF9E64");
	CHECK(syntax_of(p, "Parameter") == "#E0AF68");    // "parameter.declaration" has a modifier: not used
	CHECK(syntax_of(p, "Namespace") == "#0DB9D7");    // semanticTokenColors
	CHECK(syntax_of(p, "Property") == "#73DACA");     // semanticTokenColors, an object
	CHECK(syntax_of(p, "Directive") == "#7DCFFF");
	CHECK(syntax_of(p, "Macro") == "#7AA2F7");        // entity.name.function.preprocessor: entity.name.function's, as TextMate does
	CHECK(syntax_of(p, "Tag") == "#F7768E");
	CHECK(syntax_of(p, "Attribute") == "#73DACA");    // from Property
	// the comment was too faint for the canvas: lifted to 2.4
	const auto comment = vt::parse_color(syntax_of(p, "Comment"));
	CHECK(comment && vt::contrast(*comment, *vt::parse_color(p.canvas)) >= 2.4);
	CHECK(p.syntax.size() == 21);
	CHECK(p.about.find("Sample Night") != std::string::npos && p.about.find("someone") != std::string::npos && p.about.find("MIT") != std::string::npos);
	// every field filled
	for (const std::string* f : { &p.window, &p.sidebar, &p.canvas, &p.elevated, &p.strip, &p.input, &p.code_bg, &p.text, &p.muted, &p.dim,
			 &p.placeholder, &p.disabled, &p.accent, &p.accent_hover, &p.accent_press, &p.on_accent, &p.secondary, &p.green, &p.amber, &p.red,
			 &p.cyan, &p.hair, &p.hair_strong, &p.hover, &p.row_hover, &p.row_selected, &p.selection, &p.shadow, &p.scroll, &p.wallpaper })
		CHECK(!f->empty());
	const std::string xml = theme_xml::render(p);
	CHECK(xml.find("<Theme Name=\"SampleNight\" Look=\"RavenDark\" Dark=\"true\" Accent=\"#7AA2F7\"") != std::string::npos);
	CHECK(xml.find("Keyword=\"#BB9AF7\"") != std::string::npos);
	CHECK(xml.find("CornerRadius=\"6\" ControlHeight=\"28\"") != std::string::npos); // the macOS shapes, always
	const auto back = Json::parse(theme_xml::to_json(p));
	CHECK(back && (*back)["canvas"].as_string() == "#1A1B26" && (*back)["syntax"]["Keyword"].as_string() == "#BB9AF7");
}

void test_fallbacks_and_contrast() {
	// almost nothing: a light theme with a pale foreground and no token colors
	const auto theme = vt::load(R"({ "colors": { "editor.background": "#FAFAFA", "editor.foreground": "#C8C8C8" } })", "t.json", {});
	CHECK(theme.has_value());
	if (!theme) return;
	vt::Meta meta;
	meta.title = "Pale";
	const theme_xml::Palette p = vt::convert(*theme, meta);
	CHECK(!p.dark); // from the background's luminance
	const vt::Color canvas = *vt::parse_color(p.canvas), sidebar = *vt::parse_color(p.sidebar);
	CHECK(vt::contrast(*vt::parse_color(p.text), canvas) >= 4.5);
	CHECK(vt::contrast(*vt::parse_color(p.text), sidebar) >= 4.5);
	CHECK(vt::contrast(*vt::parse_color(p.muted), canvas) >= 4.5);
	CHECK(vt::contrast(*vt::parse_color(p.accent), canvas) >= 3.0);
	CHECK(vt::contrast(*vt::parse_color(p.on_accent), *vt::parse_color(p.accent)) >= 3.0);
	for (const auto& [k, v] : p.syntax) CHECK(vt::contrast(*vt::parse_color(v), canvas) >= (k == "Comment" ? 2.4 : 3.0));
	CHECK(p.selection.size() == 9); // the accent, translucent
	CHECK(p.name == "Pale");
	// a uiTheme decides when the file has no type
	meta.ui_theme = "vs-dark";
	const auto gray = vt::load(R"({ "type": "light", "colors": { "editor.background": "#808080" } })", "t.json", {});
	CHECK(gray && vt::convert(*gray, meta).dark);
	meta.ui_theme = "vs";
	CHECK(gray && !vt::convert(*gray, meta).dark);
	// a background that contradicts the type wins (a light theme typed "dark")
	meta.ui_theme.clear();
	const auto mislabeled = vt::load(R"({ "type": "dark", "colors": { "editor.background": "#E6E7ED" } })", "t.json", {});
	CHECK(mislabeled && !vt::convert(*mislabeled, meta).dark);
	meta.ui_theme = "vs-dark";
	// colors set to null are ignored
	const auto nulls = vt::load(R"({ "type": "dark", "colors": { "editor.background": null, "focusBorder": null } })", "t.json", {});
	CHECK(nulls && vt::convert(*nulls, meta).canvas == "#1E1E1E");
}

void test_tmtheme() {
	std::map<std::string, std::string> files = { { "themes/Old.tmTheme", R"(<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict><key>name</key><string>Old</string><key>settings</key><array>
<dict><key>settings</key><dict><key>background</key><string>#272822</string><key>foreground</key><string>#F8F8F2</string></dict></dict>
<dict><key>name</key><string>Keyword</string><key>scope</key><string>keyword, storage</string><key>settings</key><dict><key>foreground</key><string>#F92672</string></dict></dict>
<dict><key>scope</key><string>string</string><key>settings</key><dict><key>fontStyle</key><string/><key>foreground</key><string>#E6DB74</string></dict></dict>
</array></dict></plist>)" } };
	auto loader = [&files](const std::string& p) -> std::optional<std::string> {
		const auto it = files.find(p);
		return it == files.end() ? std::nullopt : std::optional<std::string>(it->second);
	};
	const auto theme = vt::load(R"({"name":"Wrap","type":"dark","tokenColors":"./Old.tmTheme"})", "themes/wrap.json", loader);
	CHECK(theme.has_value());
	if (!theme) return;
	CHECK(vt::match_scope(*theme, "keyword.control") == "#F92672");
	CHECK(vt::match_scope(*theme, "storage.type") == "#F92672");
	CHECK(vt::match_scope(*theme, "string.quoted") == "#E6DB74");
	CHECK(theme->color("editor.background") == "#272822");
	// a .tmTheme imported on its own
	const auto alone = vt::load(files["themes/Old.tmTheme"], "Old.tmTheme", {});
	CHECK(alone && alone->name == "Old" && vt::match_scope(*alone, "string") == "#E6DB74");
}

void test_extension() {
	const auto ext = vt::read_extension(R"({ "name": "theme-x", "displayName": "%displayName%", "publisher": "acme", "version": "1.2.3",
		"license": "MIT", "repository": { "url": "https://github.com/acme/x" },
		"contributes": { "themes": [ { "label": "%themeLabel%", "uiTheme": "vs-dark", "path": "./themes/x-dark.json" },
		                             { "label": "X Light", "uiTheme": "vs", "path": "themes/x-light.json" } ] } })",
		R"({ "displayName": "Theme X", "themeLabel": "X Dark" })");
	CHECK(ext.has_value());
	if (!ext) return;
	CHECK(ext->display_name == "Theme X");
	CHECK(ext->repository == "https://github.com/acme/x");
	CHECK(ext->themes.size() == 2);
	CHECK(ext->themes.size() == 2 && ext->themes[0].label == "X Dark" && ext->themes[0].path == "themes/x-dark.json");
	CHECK(ext->themes.size() == 2 && ext->themes[1].ui_theme == "vs");
	CHECK(!vt::read_extension("[]"));
}

void test_ids() {
	CHECK(vt::id_from_title("Tokyo Night Storm") == "TokyoNightStorm");
	CHECK(vt::id_from_title("Ros\xC3\xA9 Pine Moon") == "RosePineMoon");
	CHECK(vt::id_from_title("Catppuccin Frapp\xC3\xA9") == "CatppuccinFrappe");
	CHECK(vt::id_from_title("SynthWave '84") == "SynthWave84");
	CHECK(vt::id_from_title("one dark-pro") == "OneDarkPro");
	CHECK(vt::id_from_title("1984") == "Theme1984");
	CHECK(theme_xml::comment_safe("a -- b <c>\nd-") == "a \xE2\x80\x93 b <c> d- ");
}

const char kZip[] =
"\x50\x4b\x03\x04\x14\x00\x00\x00\x00\x00\x00\x00\x21\x00\xcb\xaf\x5c\x71\x0b\x00\x00\x00\x0b\x00\x00\x00\x14\x00\x00\x00\x65\x78\x74\x65\x6e\x73\x69\x6f\x6e\x2f"
"\x73\x74\x6f\x72\x65\x64\x2e\x74\x78\x74\x70\x6c\x61\x69\x6e\x20\x62\x79\x74\x65\x73\x50\x4b\x03\x04\x14\x00\x00\x00\x08\x00\x00\x07\x96\x5d\xaf\xac\x1b\x56\x09"
"\x00\x00\x00\x07\x00\x00\x00\x14\x00\x00\x00\x65\x78\x74\x65\x6e\x73\x69\x6f\x6e\x2f\x73\x68\x6f\x72\x74\x2e\x6a\x73\x6f\x6e\xab\x56\x4a\x54\xb2\x32\xac\x05\x00"
"\x50\x4b\x03\x04\x14\x00\x00\x00\x08\x00\x00\x07\x96\x5d\x9f\x47\xd6\x7e\xc5\x03\x00\x00\xf8\x2b\x00\x00\x12\x00\x00\x00\x65\x78\x74\x65\x6e\x73\x69\x6f\x6e\x2f"
"\x6c\x6f\x6e\x67\x2e\x74\x78\x74\x9d\x9a\x49\x76\x14\x41\x0c\x05\xf7\x9c\xa2\x8e\x50\xaa\x9c\xb9\x0d\x83\x01\x43\xe3\x06\x1b\x33\x9d\x9e\x07\xad\xff\x59\x47\xad"
"\xfd\xf4\x32\xb3\x14\xa9\x94\xa2\x7d\xb9\x7f\xb8\xdb\xf6\x97\xdb\xb7\x0f\x77\xdb\xd7\xe7\xfb\x37\x9f\xb6\xd7\x8f\xd7\x1f\x0f\xdb\xbb\xeb\xcf\xed\xe3\xf3\xe7\x2f"
"\x4f\xdb\xf5\xfb\xdd\xe3\xbf\x3f\x5f\x5e\xfd\xfe\xb5\xbd\xbd\xbe\xdf\xf6\x17\x97\xbf\x51\xc1\xa2\xe2\x16\x75\xb0\xa8\x7a\x8b\x2a\x2c\x6a\xdd\xa2\x2a\xdc\x61\xbf"
"\x85\x35\x16\x76\xb4\x5b\x58\x67\x61\x25\x57\x1b\xf0\x83\xe4\xd9\x26\x0b\xeb\xf9\x21\x17\x0b\x9b\x99\xb5\x80\x88\x94\x0c\x83\x8c\x1c\xb9\xcb\xa0\x94\x8c\x8c\x83"
"\x9c\x8c\x23\xe3\x20\x29\x0a\x83\xa4\x14\x7d\x4d\x88\x4a\xd7\x7a\x90\x95\x95\x64\x06\x84\xa5\x28\x7d\x90\x96\x91\x95\xe1\x80\xb4\x44\x9e\xef\x80\xb8\xb4\xdc\xe7"
"\x01\x71\x59\x79\xf5\x0e\x88\x4b\x4d\x3c\x0f\x88\xcb\x52\xed\x83\xbc\x54\x9d\x0f\xf2\xb2\xb4\x4f\xc8\x4b\x53\xfe\x20\x2f\x33\xc3\x20\x2e\x3d\xf1\x2c\x10\x97\x23"
"\x6f\x7b\x81\xb8\xcc\xdc\x67\x81\xb8\x34\x3d\x42\x10\x97\x23\xb1\x2e\x10\x97\x99\x25\xbe\x40\x5c\x7a\x62\x56\xe8\x4b\xa4\x3c\x40\x5c\x42\xeb\x51\x5c\xf2\xfa\x15"
"\xca\x4b\xc6\x55\xc8\x4b\xcd\xbc\x57\xc8\x4b\xc9\xfc\x55\xc8\x4b\x68\x3d\xc8\x8b\x8e\x47\xab\x4b\x56\x89\x0a\x71\x99\x99\xf6\x0a\x71\x19\xea\xae\x20\x2e\x43\xeb"
"\x41\x5c\x86\xce\x47\x5f\xa3\x8c\x6b\x10\x17\xed\xb3\x41\x5c\xf4\x5d\x1a\xc4\x45\x79\x68\xb4\xc9\xd5\xf9\x20\x2f\xea\x72\x21\x2e\xa2\xba\xd1\xea\x92\xb7\xa8\xd1"
"\x46\x57\xeb\xd1\x4e\x57\xe7\xa3\xad\x6e\xc6\x75\xda\xbc\x64\x15\xec\xb4\xba\x68\x6c\x80\xb8\xa8\xca\x77\x88\x8b\x5e\x95\x4e\x7b\xdd\xcc\x5f\x87\xbc\xe8\xd5\xec"
"\x90\x17\xbd\xd2\x1d\xf2\xa2\xae\xa0\x53\x5e\x94\x07\xca\x4b\x8e\x6f\x10\x17\xf5\x58\x03\xe2\xa2\x9e\x6e\xd0\xd1\x28\xab\xc4\xa0\xd5\x25\x31\x1b\x10\x17\xf5\xc8"
"\x03\xe2\xa2\x9e\x7c\x40\x5c\x34\x03\x0c\xda\xbc\x24\xd6\x83\xbe\x46\xca\x1f\xc4\x45\x33\xd5\x84\xbc\x68\x86\x9b\x90\x17\xcd\x8c\x13\xf2\xa2\x19\x75\xd2\x66\x37"
"\xc3\x20\x2e\x9a\xc0\x27\x1d\x8d\xf2\xb6\x4f\x88\x8b\x0c\xc3\x84\xb8\x28\x7b\xb4\xd5\xd5\xd7\xa4\xad\xae\x74\x0d\x6d\x75\xb3\xc8\x2f\xfa\x18\xe5\xed\x5b\x90\x16"
"\xb9\xaf\x05\x69\x91\x6a\x5b\xb4\xd7\xcd\x30\x4a\x4b\x86\x41\x58\x32\x79\x0b\xb2\x92\x15\x62\x41\x56\xb4\x1a\x44\x45\xca\x6c\xa7\x85\x45\x71\xd4\xe3\x76\x05\x9e"
"\x64\x25\x76\x08\x4b\xf1\x8a\xf4\x2d\xf2\x19\xe9\x24\xed\x8f\x4a\x9b\x17\xfb\xd2\x73\xf5\x25\x76\x08\x8d\x8d\xe9\x4e\xb1\x91\x32\xa5\x6a\xd7\xce\x14\xcb\x5d\xc5"
"\x9d\x7c\x91\x82\xda\x5d\x6b\x53\xaa\x77\xed\x4d\xb1\xe0\xb5\xf7\xa6\x33\xb5\x7e\x53\xa1\x8a\x37\x7c\x46\x08\x4e\xf3\x56\x21\x38\x6a\xd4\x82\x5a\xde\x6a\xb9\x4f"
"\x5b\x5f\x01\x40\x3d\xaf\x7a\xdf\xa0\xa2\x77\x79\xab\x90\x1c\x75\xf7\x41\x55\xef\x54\x1c\xfd\x69\x40\xa8\x52\xd7\xab\x71\x29\xb0\xec\xf5\x56\x21\x38\x1a\x08\x03"
"\xfb\x5e\x31\x8e\x85\xaf\xea\x3f\x35\xbe\x9a\xb1\x83\x2a\x5f\x0d\xf5\x41\x9d\x6f\x78\x45\x0a\x8e\xae\x23\xb5\xbe\xdd\x81\x27\xc5\x4c\x50\xef\x5b\x9c\x47\x48\x8e"
"\xd4\x53\x50\xf3\xab\x23\x52\xf3\x2b\xb5\x16\x54\xfd\xca\xe5\x05\x75\xbf\x92\x87\x41\xed\xef\xf0\x8a\x10\x9c\xe1\x33\xd2\xb7\xca\x81\x27\x05\x70\x60\x03\xec\x8f"
"\x43\x1d\x8d\x56\xa4\x0e\xd8\x00\x50\x09\x2c\xe2\xa8\x04\x36\xe2\xd4\x02\xfb\x52\x51\x0d\xec\x6b\x4c\x45\xb0\x0b\x07\x35\xc1\x2e\x55\x54\x05\xbb\x38\x52\x17\xec"
"\x72\x4c\x65\xb0\x1f\x00\x6a\x83\xfd\xe4\x50\x1d\xec\x47\x8e\xfa\x60\x3f\xab\x58\x08\x0b\x00\x6c\x84\xd5\x3a\x50\x25\xec\x66\x05\x3b\x61\xc5\x9d\xfc\x41\x3b\xa8"
"\x14\x76\x03\x48\xad\xb0\x5b\x4e\xea\x85\xdd\xe4\x52\x31\xec\xb6\x9a\x9a\x61\x37\xf2\x54\x0d\x7b\x74\xa0\x6e\xd8\xc3\x0a\x95\xc3\x1e\x8f\xa8\x1d\xf6\x40\x46\xf5"
"\xb0\x47\x40\xea\x87\xff\xff\xaf\x0e\x15\xc4\x02\x80\x1a\x62\x2d\x48\x0d\xb1\x07\x79\xaa\x88\xad\x0e\xb0\x23\x16\xaa\xd4\x12\x2b\x8b\xd4\x12\x5b\xc7\x50\x4d\x6c"
"\x01\x44\x3d\xb1\x95\x13\x35\xc5\x96\x5c\x54\x15\x5b\xab\x51\x57\x6c\x91\x47\x65\xb1\x8e\x48\x65\xb1\xbe\x29\x96\xc5\x8a\x83\xd4\xa8\x68\x50\x5b\xec\xf5\x20\x34"
"\x3e\x1f\xad\x35\x8a\xa3\xc2\xd8\x09\xe4\xc8\xfc\x01\x50\x4b\x01\x02\x14\x03\x14\x00\x00\x00\x00\x00\x00\x00\x21\x00\xcb\xaf\x5c\x71\x0b\x00\x00\x00\x0b\x00\x00"
"\x00\x14\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x80\x01\x00\x00\x00\x00\x65\x78\x74\x65\x6e\x73\x69\x6f\x6e\x2f\x73\x74\x6f\x72\x65\x64\x2e\x74\x78\x74\x50"
"\x4b\x01\x02\x14\x03\x14\x00\x00\x00\x08\x00\x00\x07\x96\x5d\xaf\xac\x1b\x56\x09\x00\x00\x00\x07\x00\x00\x00\x14\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x80"
"\x01\x3d\x00\x00\x00\x65\x78\x74\x65\x6e\x73\x69\x6f\x6e\x2f\x73\x68\x6f\x72\x74\x2e\x6a\x73\x6f\x6e\x50\x4b\x01\x02\x14\x03\x14\x00\x00\x00\x08\x00\x00\x07\x96"
"\x5d\x9f\x47\xd6\x7e\xc5\x03\x00\x00\xf8\x2b\x00\x00\x12\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x80\x01\x78\x00\x00\x00\x65\x78\x74\x65\x6e\x73\x69\x6f\x6e"
"\x2f\x6c\x6f\x6e\x67\x2e\x74\x78\x74\x50\x4b\x05\x06\x00\x00\x00\x00\x03\x00\x03\x00\xc4\x00\x00\x00\x6d\x04\x00\x00\x00\x00";

void test_zip() {
	zip::Archive archive;
	CHECK(archive.open(std::string_view(kZip, sizeof(kZip) - 1)));
	CHECK(archive.entries().size() == 3);
	CHECK(archive.read("extension/stored.txt") == std::optional<std::string>("plain bytes"));
	CHECK(archive.read("extension/short.json") == std::optional<std::string>("{\"a\":1}"));
	std::string expect;
	for (int i = 0; i < 200; ++i) expect += "line " + std::to_string(i) + ": the quick brown fox jumps over the lazy dog " + std::to_string(i * i % 97) + "\n";
	CHECK(archive.read("extension/long.txt") == std::optional<std::string>(expect));
	CHECK(archive.find_nocase("EXTENSION/SHORT.JSON") != nullptr);
	CHECK(!archive.read("extension/missing"));
	CHECK(!archive.read("extension/long.txt", 100)); // over the limit
	// corrupt input never crashes
	zip::Archive bad;
	CHECK(!bad.open("PK\x05\x06 not really"));
	std::string broken(kZip, sizeof(kZip) - 1);
	for (size_t i = 60; i < 400; i += 7) broken[i] = static_cast<char>(broken[i] ^ 0x5A);
	if (bad.open(broken))
		for (const auto& e : bad.entries()) (void)bad.read(e);
	CHECK(!zip::inflate("\xFF\xFF\xFF"));
}

// render() is gen_themes.py's theme(): Cupertino Light, byte for byte
void test_render_matches_generator() {
	theme_xml::Palette p;
	p.name = "CupertinoLight";
	p.title = "Cupertino Light";
	p.about = "macOS light (design/cupertino_native_studio): cool gray shell, white canvas, system blue, AI purple.";
	p.dark = false;
	p.wallpaper = "#F5F5F7,#F5F5F7,#F5F5F7";
	p.window = "#F5F5F7"; p.sidebar = "#FBFBFD"; p.canvas = "#FFFFFF"; p.elevated = "#FFFFFF"; p.strip = "#EBEBF0";
	p.input = "#FFFFFF"; p.code_bg = "#F5F5F7";
	p.text = "#1D1D1F"; p.muted = "#58585C"; p.dim = "#6C6C71"; p.placeholder = "#707075"; p.disabled = "#B0B0B5";
	p.accent = "#007AFF"; p.accent_hover = "#1A88FF"; p.accent_press = "#0062CC"; p.on_accent = "#FFFFFF";
	p.secondary = "#AF52DE"; p.green = "#248A3D"; p.amber = "#C76A00"; p.red = "#D70015"; p.cyan = "#007AFF"; p.amber_tint = "#FF9500";
	p.hair = "#E5E5EA"; p.hair_strong = "#D1D1D6"; p.hover = "#E8E8ED"; p.row_hover = "#ECECEF";
	p.row_selected = "#E5F0FF"; p.selection = "#B3D7FF"; p.shadow = "#00000024"; p.scroll = "#0000002E";
	p.syntax = { { "Keyword", "#AD3DA4" }, { "Type", "#703DAA" }, { "Function", "#326D74" }, { "Method", "#326D74" }, { "Property", "#3E8087" },
		{ "Variable", "#1D1D1F" }, { "Parameter", "#5D6C79" }, { "Constant", "#272AD8" }, { "Namespace", "#3F6E74" }, { "Macro", "#78492A" },
		{ "String", "#C41A16" }, { "Number", "#1C00CF" }, { "Comment", "#5D6C79" }, { "Punctuation", "#1D1D1F" }, { "Directive", "#78492A" },
		{ "Tag", "#AD3DA4" }, { "Attribute", "#947100" }, { "Heading", "#0B4F79" }, { "Strong", "#1D1D1F" }, { "Emphasis", "#5D6C79" },
		{ "Link", "#0E0EFF" } };
	std::ifstream in(std::string(SOURCE_DIR) + "/ui/themes/cupertino_light.xml", std::ios::binary);
	std::stringstream file;
	file << in.rdbuf();
	const std::string rendered = theme_xml::render(p);
	CHECK(!file.str().empty());
	CHECK(rendered == file.str());
	if (rendered != file.str()) {
		size_t at = 0;
		while (at < rendered.size() && at < file.str().size() && rendered[at] == file.str()[at]) ++at;
		std::printf("first difference at %zu: ...%s\n", at, rendered.substr(at > 40 ? at - 40 : 0, 120).c_str());
		std::ofstream("/tmp/odin_render_mismatch.xml", std::ios::binary) << rendered;
	}
}

// "Increase Contrast": the same theme, its quiet colors louder
void test_more_contrast() {
	std::ifstream in(std::string(SOURCE_DIR) + "/ui/themes/midnight_cupertino.xml", std::ios::binary);
	std::stringstream file;
	file << in.rdbuf();
	const std::string xml = file.str(), more = theme_xml::more_contrast(xml);
	CHECK(!xml.empty() && more != xml);
	CHECK(more.find("Class=\"dim\" Text=\"#98989D\"") == std::string::npos && more.find("Separator=\"#FFFFFF14\"") == std::string::npos);
	CHECK(more.find("Accent=\"#0A84FF\"") != std::string::npos && more.find(" Text=\"#E4E1E7\"") != std::string::npos);
	CHECK(std::count(more.begin(), more.end(), '<') == std::count(xml.begin(), xml.end(), '<'));
	CHECK(theme_xml::more_contrast("<Theme/>") == "<Theme/>");
	// "Reduce Transparency": what floats is solid, nothing else moves
	const std::string solid = theme_xml::opaque(xml);
	CHECK(xml.find("Popup=\"#26262DFF\"") == std::string::npos && solid.find("Popup=\"#26262DFF\"") != std::string::npos);
	CHECK(solid.find("Class=\"overlay\" Background=\"#26262DFF\" Panel=\"#26262DFF\"") != std::string::npos);
	CHECK(solid.size() == xml.size() && theme_xml::opaque(solid) == solid && theme_xml::opaque("<Theme/>") == "<Theme/>");
}

} // namespace

int main() {
	test_more_contrast();
	test_jsonc();
	test_colors();
	test_join();
	test_include_and_precedence();
	test_convert_full();
	test_fallbacks_and_contrast();
	test_tmtheme();
	test_extension();
	test_ids();
	test_zip();
	test_render_matches_generator();
	std::printf("%d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
