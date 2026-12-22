#include "core/vscode_theme.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace ed::vscode_theme {

// ---------------------------------------------------------------------------
//  JSONC
// ---------------------------------------------------------------------------

std::optional<Json> parse_jsonc(std::string_view text) {
	if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);
	std::string out;
	out.reserve(text.size());
	auto drop_trailing_comma = [&out] {
		size_t at = out.size();
		while (at > 0 && (out[at - 1] == ' ' || out[at - 1] == '\t' || out[at - 1] == '\n' || out[at - 1] == '\r')) --at;
		if (at > 0 && out[at - 1] == ',') out.erase(at - 1, 1);
	};
	for (size_t i = 0; i < text.size(); ++i) {
		const char c = text[i];
		if (c == '"') {
			// a string, its escapes kept as they are
			out += c;
			for (++i; i < text.size(); ++i) {
				out += text[i];
				if (text[i] == '\\' && i + 1 < text.size()) out += text[++i];
				else if (text[i] == '"') break;
			}
		} else if (c == '/' && i + 1 < text.size() && text[i + 1] == '/') {
			while (i < text.size() && text[i] != '\n') ++i;
			out += '\n';
		} else if (c == '/' && i + 1 < text.size() && text[i + 1] == '*') {
			const size_t end = text.find("*/", i + 2);
			if (end == std::string_view::npos) break;
			i = end + 1;
			out += ' ';
		} else if (c == '}' || c == ']') {
			drop_trailing_comma();
			out += c;
		} else {
			out += c;
		}
	}
	return Json::parse(out);
}

// ---------------------------------------------------------------------------
//  colors
// ---------------------------------------------------------------------------

namespace {

int hexval(char c) {
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

double channel(float v) {
	const double c = v;
	return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
}

const Color kWhite{ 1, 1, 1, 1 }, kBlack{ 0, 0, 0, 1 };

} // namespace

std::optional<Color> parse_color(std::string_view t) {
	while (!t.empty() && (t.front() == ' ' || t.front() == '\t')) t.remove_prefix(1);
	while (!t.empty() && (t.back() == ' ' || t.back() == '\t')) t.remove_suffix(1);
	if (t.size() < 4 || t[0] != '#') return std::nullopt;
	t.remove_prefix(1);
	for (char c : t)
		if (hexval(c) < 0) return std::nullopt;
	auto two = [&](size_t at) { return static_cast<float>(hexval(t[at]) * 16 + hexval(t[at + 1])) / 255.0f; };
	auto one = [&](size_t at) { return static_cast<float>(hexval(t[at]) * 17) / 255.0f; };
	Color c;
	if (t.size() == 3 || t.size() == 4) {
		c = { one(0), one(1), one(2), t.size() == 4 ? one(3) : 1.0f };
	} else if (t.size() == 6 || t.size() == 8) {
		c = { two(0), two(2), two(4), t.size() == 8 ? two(6) : 1.0f };
	} else {
		return std::nullopt;
	}
	return c;
}

std::string hex(Color c) {
	auto b = [](float v) { return static_cast<int>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
	char out[10];
	if (b(c.a) >= 255) std::snprintf(out, sizeof(out), "#%02X%02X%02X", b(c.r), b(c.g), b(c.b));
	else std::snprintf(out, sizeof(out), "#%02X%02X%02X%02X", b(c.r), b(c.g), b(c.b), b(c.a));
	return out;
}

Color over(Color top, Color bottom) {
	const float a = std::clamp(top.a, 0.0f, 1.0f);
	return { top.r * a + bottom.r * (1 - a), top.g * a + bottom.g * (1 - a), top.b * a + bottom.b * (1 - a), 1.0f };
}

Color mix(Color a, Color b, float t) { return { a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t }; }

double luminance(Color c) { return 0.2126 * channel(c.r) + 0.7152 * channel(c.g) + 0.0722 * channel(c.b); }

double contrast(Color a, Color b) {
	const double la = luminance(a), lb = luminance(b);
	return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
}

Color ensure_contrast(Color c, Color bg, double ratio) {
	c.a = 1.0f;
	if (contrast(c, bg) >= ratio) return c;
	// toward the end that contrasts more with the background
	const Color target = contrast(kWhite, bg) >= contrast(kBlack, bg) ? kWhite : kBlack;
	for (int step = 1; step <= 40; ++step) {
		const Color moved = mix(c, target, static_cast<float>(step) / 40.0f);
		if (contrast(moved, bg) >= ratio) return moved;
	}
	return target;
}

// ---------------------------------------------------------------------------
//  loading a theme
// ---------------------------------------------------------------------------

std::string Theme::color(std::string_view key) const {
	for (auto it = colors.rbegin(); it != colors.rend(); ++it)
		if (it->first == key) return it->second;
	return {};
}

std::string join(const std::string& from_file, const std::string& relative) {
	std::string rel = relative;
	std::replace(rel.begin(), rel.end(), '\\', '/');
	std::vector<std::string> parts;
	auto push = [&parts](std::string_view path) {
		size_t start = 0;
		while (start <= path.size()) {
			const size_t slash = path.find('/', start);
			const std::string_view part = path.substr(start, slash == std::string_view::npos ? std::string_view::npos : slash - start);
			if (part == "..") {
				if (!parts.empty()) parts.pop_back();
			} else if (!part.empty() && part != ".") {
				parts.emplace_back(part);
			}
			if (slash == std::string_view::npos) break;
			start = slash + 1;
		}
	};
	if (!rel.starts_with("/")) {
		std::string base = from_file;
		std::replace(base.begin(), base.end(), '\\', '/');
		const size_t slash = base.find_last_of('/');
		push(slash == std::string::npos ? std::string_view() : std::string_view(base).substr(0, slash));
	}
	push(rel);
	std::string out;
	for (const std::string& p : parts) out += (out.empty() ? "" : "/") + p;
	return out;
}

namespace {

std::string trim(std::string_view s) {
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
	return std::string(s);
}

std::vector<std::string> split_selectors(std::string_view list) {
	std::vector<std::string> out;
	size_t start = 0;
	while (start <= list.size()) {
		const size_t comma = list.find(',', start);
		std::string one = trim(list.substr(start, comma == std::string_view::npos ? std::string_view::npos : comma - start));
		// "source - comment": the exclusion is left out (its scope part is kept)
		if (const size_t minus = one.find(" - "); minus != std::string::npos) one = trim(std::string_view(one).substr(0, minus));
		if (!one.empty()) out.push_back(std::move(one));
		if (comma == std::string_view::npos) break;
		start = comma + 1;
	}
	return out;
}

// a tiny property list reader (a .tmTheme): dict / array / string / key; enough for tokenColors
class Plist {
public:
	explicit Plist(std::string_view text) : t_(text) {}
	std::optional<Json> document() {
		// past <?xml ?>, <!DOCTYPE>, <plist>
		while (true) {
			const size_t lt = t_.find('<', i_);
			if (lt == std::string_view::npos) return std::nullopt;
			i_ = lt;
			if (t_.compare(i_, 6, "<dict>") == 0 || t_.compare(i_, 7, "<array>") == 0) return value(0);
			const size_t gt = t_.find('>', i_);
			if (gt == std::string_view::npos) return std::nullopt;
			i_ = gt + 1;
		}
	}

private:
	std::string tag() {
		const size_t lt = t_.find('<', i_);
		if (lt == std::string_view::npos) return {};
		const size_t gt = t_.find('>', lt);
		if (gt == std::string_view::npos) return {};
		i_ = gt + 1;
		return std::string(t_.substr(lt + 1, gt - lt - 1));
	}
	std::string text_until(std::string_view close) {
		const size_t end = t_.find(close, i_);
		if (end == std::string_view::npos) {
			i_ = t_.size();
			return {};
		}
		std::string s(t_.substr(i_, end - i_));
		i_ = end + close.size();
		// the entities a theme uses
		for (const auto& [from, to] : { std::pair<std::string_view, std::string_view>{ "&lt;", "<" }, { "&gt;", ">" }, { "&quot;", "\"" }, { "&apos;", "'" }, { "&amp;", "&" } }) {
			for (size_t at = s.find(from); at != std::string::npos; at = s.find(from, at + to.size())) s.replace(at, from.size(), to);
		}
		return s;
	}
	std::optional<Json> value(int depth) {
		if (depth > 32) return std::nullopt;
		const std::string open = tag();
		if (open == "dict") {
			Json j = Json::object();
			while (i_ < t_.size()) {
				const std::string k = tag();
				if (k == "/dict") return j;
				if (k != "key") return std::nullopt;
				const std::string key = text_until("</key>");
				auto v = value(depth + 1);
				if (!v) return std::nullopt;
				j.set(key, std::move(*v));
			}
			return std::nullopt;
		}
		if (open == "array") {
			Json j = Json::array();
			while (i_ < t_.size()) {
				const size_t save = i_;
				if (tag() == "/array") return j;
				i_ = save;
				auto v = value(depth + 1);
				if (!v) return std::nullopt;
				j.push(std::move(*v));
			}
			return std::nullopt;
		}
		if (open == "string") return Json(text_until("</string>"));
		if (open == "string/") return Json(std::string());
		if (open == "integer" || open == "real") return Json(std::atof(text_until("</" + open + ">").c_str()));
		if (open == "true/") return Json(true);
		if (open == "false/") return Json(false);
		return std::nullopt;
	}
	std::string_view t_;
	size_t i_ = 0;
};

void add_rules(Theme& theme, const Json& list) {
	for (const Json& entry : list.items()) {
		const Json& settings = entry["settings"];
		const std::string fg = settings["foreground"].as_string();
		const Json& scope = entry["scope"];
		if (scope.is_null() || (scope.is_string() && trim(scope.as_string()).empty())) {
			// a rule without scope: the global foreground / background (old themes, .tmTheme files)
			if (!fg.empty()) theme.colors.insert(theme.colors.begin(), { "editor.foreground", fg });
			if (const std::string bg = settings["background"].as_string(); !bg.empty())
				theme.colors.insert(theme.colors.begin(), { "editor.background", bg });
			if (const std::string sel = settings["selection"].as_string(); !sel.empty())
				theme.colors.insert(theme.colors.begin(), { "editor.selectionBackground", sel });
			continue;
		}
		if (fg.empty()) continue;
		Rule rule;
		if (scope.is_string()) rule.selectors = split_selectors(scope.as_string());
		else
			for (const Json& s : scope.items())
				for (std::string& one : split_selectors(s.as_string())) rule.selectors.push_back(std::move(one));
		rule.foreground = fg;
		if (!rule.selectors.empty()) theme.rules.push_back(std::move(rule));
	}
}

bool load_into(Theme& theme, std::string_view text, const std::string& path, const Loader& loader, int depth, std::string* error) {
	if (depth > 8) {
		if (error) *error = "includes nest too deep";
		return false;
	}
	auto json = parse_jsonc(text);
	if (!json || !json->is_object()) {
		if (error) *error = path + " is not a theme (not JSON)";
		return false;
	}
	const Json& j = *json;
	if (const std::string include = j["include"].as_string(); !include.empty()) {
		const std::string base_path = join(path, include);
		const auto base = loader ? loader(base_path) : std::nullopt;
		if (!base) {
			if (error) *error = "the included theme " + base_path + " is missing";
			return false;
		}
		if (!load_into(theme, *base, base_path, loader, depth + 1, error)) return false;
	}
	if (const std::string name = j["name"].as_string(); !name.empty()) theme.name = name;
	if (const std::string type = j["type"].as_string(); !type.empty()) theme.type = type;
	for (const auto& [key, value] : j["colors"].members())
		if (value.is_string()) theme.colors.emplace_back(key, value.as_string());
	const Json& tokens = j["tokenColors"];
	if (tokens.is_array()) {
		add_rules(theme, tokens);
	} else if (tokens.is_string() && !tokens.as_string().empty()) {
		const std::string token_path = join(path, tokens.as_string());
		const auto file = loader ? loader(token_path) : std::nullopt;
		if (file) {
			std::string_view body(*file);
			while (!body.empty() && std::isspace(static_cast<unsigned char>(body.front()))) body.remove_prefix(1);
			if (body.starts_with("<")) {
				if (auto plist = Plist(body).document()) add_rules(theme, (*plist)["settings"]);
			} else if (auto tj = parse_jsonc(body)) {
				add_rules(theme, tj->is_array() ? *tj : (*tj)["tokenColors"]);
			}
		}
	}
	if (j.has("semanticHighlighting")) theme.semantic_highlighting = j["semanticHighlighting"].as_bool();
	for (const auto& [key, value] : j["semanticTokenColors"].members()) {
		std::string fg = value.is_string() ? value.as_string() : value["foreground"].as_string();
		if (!fg.empty()) theme.semantic.emplace_back(key, std::move(fg));
	}
	return true;
}

} // namespace

std::optional<Theme> load(std::string_view text, const std::string& path, const Loader& loader, std::string* error) {
	Theme theme;
	// a .tmTheme on its own (Import Theme File…)
	std::string_view body = text;
	while (!body.empty() && std::isspace(static_cast<unsigned char>(body.front()))) body.remove_prefix(1);
	if (body.starts_with("<")) {
		auto plist = Plist(body).document();
		if (!plist) {
			if (error) *error = path + " is not a theme";
			return std::nullopt;
		}
		theme.name = (*plist)["name"].as_string();
		add_rules(theme, (*plist)["settings"]);
		return theme;
	}
	if (!load_into(theme, text, path, loader, 0, error)) return std::nullopt;
	return theme;
}

std::string match_scope(const Theme& theme, std::string_view scope) {
	int best = 0;
	const std::string* found = nullptr;
	for (const Rule& rule : theme.rules) {
		for (const std::string& selector : rule.selectors) {
			// a descendant selector: only under a language ("source.cpp keyword": its last scope matched,
			// ranked behind every plain selector); others ("comment.block.documentation markup",
			// "heading.1.markdown entity.name") are about contexts a lone scope is not in
			const size_t space = selector.find_last_of(' ');
			const bool descendant = space != std::string::npos;
			if (descendant) {
				bool language = true;
				std::string_view parents = std::string_view(selector).substr(0, space);
				while (!parents.empty()) {
					const size_t gap = parents.find(' ');
					const std::string_view parent = parents.substr(0, gap);
					if (!parent.empty() && !parent.starts_with("source.") && !parent.starts_with("text.") && parent != "source" && parent != "text") language = false;
					parents = gap == std::string_view::npos ? std::string_view() : parents.substr(gap + 1);
				}
				if (!language) continue;
			}
			const std::string_view last = descendant ? std::string_view(selector).substr(space + 1) : std::string_view(selector);
			if (last.empty()) continue;
			if (!(scope == last || (scope.size() > last.size() && scope.starts_with(last) && scope[last.size()] == '.'))) continue;
			const int parts = 1 + static_cast<int>(std::count(last.begin(), last.end(), '.'));
			const int score = parts + (descendant ? 0 : 100);
			if (score >= best) { // a later rule wins a tie
				best = score;
				found = &rule.foreground;
			}
		}
	}
	return found ? *found : std::string();
}

// ---------------------------------------------------------------------------
//  -> the editor's palette
// ---------------------------------------------------------------------------

std::string id_from_title(std::string_view title) {
	std::string out;
	bool start = true;
	for (size_t i = 0; i < title.size(); ++i) {
		unsigned char c = static_cast<unsigned char>(title[i]);
		char plain = 0;
		if (c == 0xC3 && i + 1 < title.size()) {
			// Latin-1 letters folded to ASCII (é -> e)
			static const char* const fold = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";
			const unsigned char next = static_cast<unsigned char>(title[++i]);
			if (next >= 0x80 && next <= 0xBF) plain = fold[next - 0x80];
		} else if (c < 0x80) {
			plain = static_cast<char>(c);
		} else {
			while (i + 1 < title.size() && (static_cast<unsigned char>(title[i + 1]) & 0xC0) == 0x80) ++i;
		}
		if (std::isalnum(static_cast<unsigned char>(plain))) {
			out += start ? static_cast<char>(std::toupper(static_cast<unsigned char>(plain))) : plain;
			start = false;
		} else if (plain != '\'') {
			start = true;
		}
	}
	if (out.empty() || std::isdigit(static_cast<unsigned char>(out[0]))) out = "Theme" + out;
	return out;
}

namespace {

std::optional<Color> color_of(const Theme& t, std::string_view key) {
	const std::string v = t.color(key);
	return v.empty() ? std::nullopt : parse_color(v);
}

float chroma(Color c) { return std::max({ c.r, c.g, c.b }) - std::min({ c.r, c.g, c.b }); }

// the first of `keys` the theme gives, over `base`, close enough to it (a shell surface must not jump out)
Color surface(const Theme& t, std::initializer_list<const char*> keys, Color base, Color fallback, double max_contrast) {
	for (const char* key : keys) {
		if (auto c = color_of(t, key)) {
			const Color solid = over(*c, base);
			if (contrast(solid, base) <= max_contrast) return solid;
		}
	}
	return fallback;
}

// the first of `keys` the theme gives with some color in it (an error foreground of gray is not a red)
std::optional<Color> first(const Theme& t, std::initializer_list<const char*> keys, Color bg) {
	for (const char* key : keys) {
		auto c = color_of(t, key);
		if (!c || c->a < 0.35f) continue;
		const Color solid = over(*c, bg);
		if (chroma(solid) >= 0.15f) return solid;
	}
	return std::nullopt;
}

struct SyntaxKey {
	const char* name;
	std::initializer_list<const char*> scopes;
};

} // namespace

theme_xml::Palette convert(const Theme& t, const Meta& meta) {
	theme_xml::Palette p;
	// light or dark: the file's type, else package.json's uiTheme, else the background's luminance
	const auto raw_bg = color_of(t, "editor.background");
	std::string type = t.type;
	std::transform(type.begin(), type.end(), type.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	// (VS Code itself takes the base from package.json's uiTheme: it wins over the file's type)
	bool dark;
	if (meta.ui_theme == "vs" || meta.ui_theme == "hc-light") dark = false;
	else if (meta.ui_theme == "vs-dark" || meta.ui_theme == "hc-black") dark = true;
	else if (type == "dark" || type == "hc" || type == "hc-black" || type == "hcdark") dark = true;
	else if (type == "light" || type == "hclight" || type == "hc-light") dark = false;
	else dark = raw_bg ? luminance(*raw_bg) < 0.35 : true;
	// a background that says otherwise wins (a light theme typed "dark" by mistake)
	if (raw_bg && dark && luminance(*raw_bg) > 0.45) dark = false;
	else if (raw_bg && !dark && luminance(*raw_bg) < 0.12) dark = true;
	p.dark = dark;

	const Color canvas = over(raw_bg.value_or(dark ? Color{ 0.118f, 0.118f, 0.118f, 1 } : kWhite), dark ? kBlack : kWhite);
	const Color fg_raw = over(color_of(t, "editor.foreground").value_or(color_of(t, "foreground").value_or(dark ? Color{ 0.831f, 0.831f, 0.831f, 1 } : Color{ 0.2f, 0.2f, 0.2f, 1 })), canvas);

	// the shell: the title bar / activity bar / sidebar, when close to the canvas; else a shade of it
	const Color shade = dark ? mix(canvas, kBlack, 0.18f) : mix(canvas, Color{ 0.2f, 0.2f, 0.3f, 1 }, 0.04f);
	const Color window = surface(t, { "titleBar.activeBackground", "activityBar.background", "sideBar.background" }, canvas, shade, 1.6);
	const Color sidebar = surface(t, { "sideBar.background" }, canvas, dark ? mix(window, canvas, 0.35f) : mix(window, kWhite, 0.6f), 1.6);
	const Color elevated = surface(t, { "editorWidget.background", "dropdown.background", "menu.background", "quickInput.background" }, canvas,
		dark ? mix(canvas, kWhite, 0.06f) : kWhite, 1.8);
	const Color strip = surface(t, { "editorGroupHeader.tabsBackground", "tab.inactiveBackground" }, canvas, window, 1.6);
	std::string input;
	if (auto c = color_of(t, "input.background"); c && contrast(over(*c, canvas), canvas) <= 1.8) input = hex(*c);
	else input = dark ? theme_xml::a(hex(window), 0.75) : "#FFFFFF";
	const Color code_bg = surface(t, { "textCodeBlock.background", "textBlockQuote.background" }, canvas, window, 1.6);

	// text: readable on the canvas and on the sidebar (the explorer, the sessions)
	Color text = ensure_contrast(fg_raw, canvas, 4.5);
	text = ensure_contrast(text, sidebar, 4.5);
	Color muted = over(color_of(t, "descriptionForeground").value_or(mix(text, canvas, 0.28f)), canvas);
	muted = ensure_contrast(ensure_contrast(muted, canvas, 4.5), sidebar, 4.5);
	const Color dim = ensure_contrast(ensure_contrast(mix(text, canvas, 0.45f), canvas, 3.0), sidebar, 3.0);
	Color placeholder = mix(text, canvas, 0.55f);
	if (auto c = color_of(t, "input.placeholderForeground")) placeholder = over(*c, canvas);
	placeholder = ensure_contrast(placeholder, canvas, 2.4);
	const Color disabled = ensure_contrast(mix(text, canvas, 0.65f), canvas, 1.6);

	// the accent: the theme's brand color, a saturated one that reads on the canvas
	// (the first vivid one in this order; else the most colorful of the rest)
	std::optional<Color> accent_raw;
	bool accent_from_button = false;
	float best_chroma = 0.0f;
	for (const char* key : { "focusBorder", "activityBarBadge.background", "textLink.foreground", "button.background", "tab.activeBorderTop",
			 "progressBar.background", "list.highlightForeground", "editorCursor.foreground", "statusBarItem.remoteBackground" }) {
		auto c = color_of(t, key);
		if (!c || c->a < 0.35f) continue;
		const Color solid = over(*c, canvas);
		const float vivid = chroma(solid);
		if (vivid < 0.15f || contrast(solid, canvas) < 1.7) continue;
		if (vivid >= 0.25f) {
			accent_raw = solid;
			accent_from_button = std::strcmp(key, "button.background") == 0;
			break;
		}
		if (vivid > best_chroma) {
			best_chroma = vivid;
			accent_raw = solid;
			accent_from_button = std::strcmp(key, "button.background") == 0;
		}
	}
	if (!accent_raw) accent_raw = dark ? Color{ 0.039f, 0.518f, 1.0f, 1 } : Color{ 0.0f, 0.478f, 1.0f, 1 };
	const Color accent = ensure_contrast(*accent_raw, canvas, 3.0);
	const Color ink = dark ? mix(canvas, kBlack, 0.3f) : Color{ 0.114f, 0.114f, 0.122f, 1 };
	Color on_accent = contrast(kWhite, accent) >= 4.5 || contrast(kWhite, accent) >= contrast(ink, accent) ? kWhite : ink;
	if (accent_from_button) {
		if (auto c = color_of(t, "button.foreground"); c && contrast(over(*c, accent), accent) >= 4.5) on_accent = over(*c, accent);
	}
	const Color accent_hover = mix(accent, kWhite, dark ? 0.2f : 0.12f);
	const Color accent_press = mix(accent, kBlack, 0.15f);

	// the syntax: representative scopes of each key, TextMate's matching
	static const SyntaxKey kSyntax[] = {
		// (a probe as deep as a real token's scope: the most specific rule a theme has for it wins)
		{ "Keyword", { "keyword.control.flow", "keyword.control", "keyword", "storage.modifier", "storage" } },
		{ "Type", { "entity.name.type.class", "entity.name.type", "support.type", "entity.name.class", "storage.type" } },
		{ "Function", { "entity.name.function", "support.function", "meta.function-call" } },
		{ "Method", { "entity.name.function.member", "entity.name.function.method", "meta.method-call entity.name.function" } },
		{ "Property", { "variable.other.property", "variable.other.object.property", "support.type.property-name", "meta.property-name", "variable.other.member" } },
		{ "Variable", { "variable.other.readwrite", "variable.other", "variable" } },
		{ "Parameter", { "variable.parameter" } },
		{ "Constant", { "constant.language", "variable.other.constant", "constant.other", "support.constant", "constant" } },
		{ "Namespace", { "entity.name.namespace", "entity.name.type.namespace", "entity.name.scope-resolution", "entity.name.module" } },
		{ "Macro", { "entity.name.function.preprocessor", "entity.name.function.macro", "support.macro", "meta.preprocessor.macro" } },
		{ "String", { "string.quoted.double", "string.quoted", "string" } },
		{ "Number", { "constant.numeric" } },
		{ "Comment", { "comment.line", "comment.block", "comment" } },
		{ "Punctuation", { "punctuation.separator", "punctuation.terminator", "punctuation" } },
		{ "Directive", { "meta.preprocessor", "keyword.control.directive", "keyword.other.preprocessor", "keyword.preprocessor" } },
		{ "Tag", { "entity.name.tag" } },
		{ "Attribute", { "entity.other.attribute-name" } },
		{ "Heading", { "markup.heading", "entity.name.section" } },
		{ "Strong", { "markup.bold" } },
		{ "Emphasis", { "markup.italic" } },
		{ "Link", { "markup.underline.link", "string.other.link" } },
	};
	std::vector<std::pair<std::string, std::string>> found;
	auto get = [&found](std::string_view key) -> std::string {
		for (const auto& [k, v] : found)
			if (k == key) return v;
		return {};
	};
	for (const SyntaxKey& key : kSyntax) {
		std::string color;
		for (const char* scope : key.scopes) {
			// "meta.method-call entity.name.function": the last scope is what is looked up
			std::string_view s(scope);
			if (const size_t space = s.find_last_of(' '); space != std::string_view::npos) s = s.substr(space + 1);
			color = match_scope(t, s);
			if (!color.empty()) break;
		}
		found.emplace_back(key.name, color);
	}
	// semanticTokenColors: a plain token type (no modifiers / language) wins over TextMate's
	static const std::pair<const char*, const char*> kSemantic[] = {
		{ "namespace", "Namespace" }, { "class", "Type" }, { "type", "Type" }, { "function", "Function" }, { "method", "Method" },
		{ "property", "Property" }, { "variable", "Variable" }, { "parameter", "Parameter" }, { "enumMember", "Constant" },
		{ "macro", "Macro" }, { "keyword", "Keyword" }, { "number", "Number" }, { "string", "String" }, { "comment", "Comment" },
	};
	for (const auto& [semantic, key] : kSemantic) {
		for (const auto& [selector, fg] : t.semantic) {
			if (selector != semantic || !parse_color(fg)) continue;
			for (auto& [k, v] : found)
				if (k == key) v = fg;
		}
	}
	// what is still missing: from a related key, else the text
	auto fill = [&](const char* key, std::initializer_list<const char*> from, const std::string& last) {
		for (auto& [k, v] : found) {
			if (k != key || !v.empty()) continue;
			for (const char* f : from)
				if (v.empty()) v = get(f);
			if (v.empty()) v = last;
		}
	};
	const std::string text_hex = hex(text);
	fill("Keyword", {}, hex(accent));
	fill("Function", { "Method" }, text_hex);
	fill("Method", { "Function" }, text_hex);
	fill("Type", { "Namespace", "Keyword" }, text_hex);
	fill("Namespace", { "Type" }, text_hex);
	fill("Variable", {}, text_hex);
	fill("Property", { "Variable" }, text_hex);
	fill("Parameter", { "Variable" }, text_hex);
	fill("Number", { "Constant" }, text_hex);
	fill("Constant", { "Number" }, text_hex);
	fill("String", {}, text_hex);
	fill("Comment", {}, hex(dim));
	fill("Punctuation", {}, text_hex);
	fill("Directive", { "Keyword" }, text_hex);
	fill("Macro", { "Directive", "Function" }, text_hex);
	fill("Tag", { "Keyword" }, text_hex);
	fill("Attribute", { "Property", "Function" }, text_hex);
	fill("Heading", { "Keyword" }, text_hex);
	fill("Strong", {}, text_hex);
	fill("Emphasis", {}, text_hex);
	fill("Link", {}, hex(accent));
	for (auto& [k, v] : found) {
		const Color c = over(parse_color(v).value_or(text), canvas);
		const double need = k == "Comment" ? 2.4 : k == "Variable" ? 4.5 : 3.0;
		v = hex(ensure_contrast(c, canvas, need));
	}
	auto syntax = [&](std::string_view key) { return parse_color(get(key)).value_or(text); };

	auto status = [&](std::initializer_list<const char*> keys, Color fallback) {
		return ensure_contrast(first(t, keys, canvas).value_or(fallback), canvas, 3.0);
	};
	const Color secondary = status({ "terminal.ansiMagenta", "terminal.ansiBrightMagenta" },
		syntax("Keyword"));
	const Color green = status({ "gitDecoration.addedResourceForeground", "terminal.ansiGreen", "editorGutter.addedBackground" },
		dark ? Color{ 0.188f, 0.82f, 0.345f, 1 } : Color{ 0.141f, 0.541f, 0.239f, 1 });
	const Color amber = status({ "editorWarning.foreground", "list.warningForeground", "gitDecoration.modifiedResourceForeground", "terminal.ansiYellow" },
		dark ? Color{ 1.0f, 0.839f, 0.039f, 1 } : Color{ 0.78f, 0.416f, 0.0f, 1 });
	const Color red = status({ "errorForeground", "editorError.foreground", "list.errorForeground", "gitDecoration.deletedResourceForeground", "terminal.ansiRed" },
		dark ? Color{ 1.0f, 0.271f, 0.227f, 1 } : Color{ 0.843f, 0.0f, 0.082f, 1 });
	const Color cyan = status({ "textLink.foreground", "terminal.ansiCyan" }, accent);

	// the rows: the theme's hover / selection when the text still reads on them
	// (visible on the sidebar, not a slab: between `least` and 2.2 of contrast with it)
	auto row = [&](std::initializer_list<const char*> keys, Color base, Color fallback, Color fg, double need, double least) {
		for (const char* key : keys) {
			if (auto c = color_of(t, key)) {
				const Color solid = over(*c, base);
				const double step = contrast(solid, base);
				if (contrast(fg, solid) >= need && step >= least && step <= 2.2) return hex(*c);
			}
		}
		return hex(fallback);
	};
	const Color hover_fallback = dark ? Color{ 1, 1, 1, 0.08f } : mix(sidebar, text, 0.08f);
	const Color row_hover_fallback = dark ? Color{ 1, 1, 1, 0.05f } : mix(sidebar, text, 0.05f);

	p.name = meta.name.empty() ? id_from_title(meta.title.empty() ? (t.name.empty() ? "VS Code Theme" : t.name) : meta.title) : meta.name;
	p.title = meta.title.empty() ? (t.name.empty() ? p.name : t.name) : meta.title;
	std::string about = "converted from the VS Code theme \xE2\x80\x9C" + p.title + "\xE2\x80\x9D";
	if (!meta.author.empty()) about += " by " + meta.author;
	if (!meta.license.empty() || !meta.source.empty()) {
		about += " (";
		about += meta.license.empty() ? std::string() : meta.license + " License";
		if (!meta.source.empty()) about += (meta.license.empty() ? "" : ", ") + meta.source;
		about += ")";
	}
	about += ": its colors on the macOS shapes.";
	p.about = theme_xml::comment_safe(about);
	p.title = theme_xml::comment_safe(p.title);

	p.window = hex(window);
	p.sidebar = hex(sidebar);
	p.canvas = hex(canvas);
	p.elevated = hex(elevated);
	p.strip = hex(strip);
	p.input = input;
	p.code_bg = hex(code_bg);
	p.wallpaper = p.window + "," + p.canvas + "," + p.window;
	p.text = hex(text);
	p.muted = hex(muted);
	p.dim = hex(dim);
	p.placeholder = hex(placeholder);
	p.disabled = hex(disabled);
	p.accent = hex(accent);
	p.accent_hover = hex(accent_hover);
	p.accent_press = hex(accent_press);
	p.on_accent = hex(on_accent);
	p.secondary = hex(secondary);
	p.green = hex(green);
	p.amber = hex(amber);
	p.red = hex(red);
	p.cyan = hex(cyan);
	p.hair = dark ? "#FFFFFF14" : hex(mix(canvas, text, 0.10f));
	p.hair_strong = dark ? "#FFFFFF24" : hex(mix(canvas, text, 0.18f));
	p.hover = row({ "list.hoverBackground" }, sidebar, hover_fallback, text, 4.5, 1.06);
	p.row_hover = row({ "list.hoverBackground" }, sidebar, row_hover_fallback, text, 4.5, 1.04);
	// a selected row's text: the text on dark themes, the accent on light ones (gen_themes' shapes)
	const Color row_fallback = Color{ accent.r, accent.g, accent.b, dark ? 0.22f : 0.12f };
	p.row_selected = row({ "list.inactiveSelectionBackground", "list.activeSelectionBackground" }, sidebar, row_fallback, dark ? text : accent,
		dark ? 4.5 : 3.0, 1.15);
	if (auto c = color_of(t, "editor.selectionBackground"); c && c->a > 0.05f) p.selection = hex(*c);
	else p.selection = hex(Color{ accent.r, accent.g, accent.b, 0.3f });
	if (auto c = color_of(t, "widget.shadow"); c && c->a > 0.05f) p.shadow = hex(*c);
	else p.shadow = dark ? "#000000BF" : "#00000024";
	if (auto c = color_of(t, "scrollbarSlider.background"); c && c->a > 0.05f) p.scroll = hex(*c);
	else p.scroll = dark ? "#FFFFFF2E" : "#0000002E";
	p.syntax = std::move(found);
	return p;
}

// ---------------------------------------------------------------------------
//  an extension
// ---------------------------------------------------------------------------

std::optional<Extension> read_extension(std::string_view package_json, std::string_view nls_json) {
	auto pkg = parse_jsonc(package_json);
	if (!pkg || !pkg->is_object()) return std::nullopt;
	std::optional<Json> nls;
	if (!nls_json.empty()) nls = parse_jsonc(nls_json);
	auto localized = [&](const std::string& s) -> std::string {
		if (s.size() > 2 && s.front() == '%' && s.back() == '%' && nls) {
			const Json& v = (*nls)[s.substr(1, s.size() - 2)];
			if (v.is_string()) return v.as_string();
			if (v.is_object() && v["message"].is_string()) return v["message"].as_string();
		}
		return s;
	};
	const Json& j = *pkg;
	Extension e;
	e.name = j["name"].as_string();
	e.display_name = localized(j["displayName"].as_string());
	e.publisher = j["publisher"].as_string();
	e.version = j["version"].as_string();
	e.license = j["license"].as_string();
	e.description = localized(j["description"].as_string());
	e.repository = j["repository"].is_string() ? j["repository"].as_string() : j["repository"]["url"].as_string();
	for (const Json& th : j["contributes"]["themes"].items()) {
		Contributed c;
		c.label = localized(th["label"].as_string());
		if (c.label.empty()) c.label = localized(th["id"].as_string());
		c.ui_theme = th["uiTheme"].as_string();
		c.path = join("package.json", th["path"].as_string());
		if (!c.path.empty()) e.themes.push_back(std::move(c));
	}
	return e;
}

} // namespace ed::vscode_theme
