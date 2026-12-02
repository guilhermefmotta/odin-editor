#include "browser/picker.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <format>
#include <regex>

namespace ed::browser {

namespace {

std::string lower(std::string_view s) {
	std::string out(s);
	for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	return out;
}

std::string_view trim(std::string_view s) {
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
	return s;
}

std::vector<std::string_view> split_lines(std::string_view text) {
	std::vector<std::string_view> out;
	size_t start = 0;
	while (start <= text.size()) {
		size_t nl = text.find('\n', start);
		if (nl == std::string_view::npos) nl = text.size();
		std::string_view line = text.substr(start, nl - start);
		if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
		out.push_back(line);
		if (nl == text.size()) break;
		start = nl + 1;
	}
	return out;
}

bool is_digit(char c) { return c >= '0' && c <= '9'; }

// a CSS identifier: what is not [A-Za-z0-9_-] escaped; a leading digit as a code point
std::string css_ident(std::string_view s) {
	std::string out;
	for (size_t i = 0; i < s.size(); ++i) {
		const auto c = static_cast<unsigned char>(s[i]);
		if (i == 0 && is_digit(static_cast<char>(c))) {
			out += std::format("\\3{} ", static_cast<char>(c));
			continue;
		}
		if (std::isalnum(c) || c == '-' || c == '_' || c >= 0x80) out.push_back(static_cast<char>(c));
		else {
			out.push_back('\\');
			out.push_back(static_cast<char>(c));
		}
	}
	return out;
}

std::string css_string(std::string_view s) {
	std::string out = "\"";
	for (char c : s) {
		if (c == '"' || c == '\\') out.push_back('\\');
		out.push_back(c);
	}
	return out + "\"";
}

constexpr std::string_view kTestAttrs[] = { "data-testid", "data-test", "data-cy", "data-qa" };

const std::pair<std::string, std::string>* test_attr(const NodeStep& step) {
	for (std::string_view name : kTestAttrs)
		for (const auto& a : step.attrs)
			if (a.first == name && !a.second.empty()) return &a;
	return nullptr;
}

std::vector<std::string> stable_classes(const NodeStep& step, size_t max) {
	std::vector<std::string> out;
	for (const std::string& c : step.classes) {
		if (out.size() >= max) break;
		if (!generated_class(c)) out.push_back(c);
	}
	return out;
}

std::string base_name(std::string_view path) {
	const size_t slash = path.find_last_of("/\\");
	return std::string(slash == std::string_view::npos ? path : path.substr(slash + 1));
}

std::vector<std::pair<std::string, std::string>> string_pairs(const Json& object) {
	std::vector<std::pair<std::string, std::string>> out;
	for (const auto& [k, v] : object.members()) {
		if (v.is_string()) out.emplace_back(k, v.as_string());
		else if (v.is_number()) {
			const double d = v.as_number();
			out.emplace_back(k, d == std::floor(d) && std::fabs(d) < 1e15 ? std::to_string(static_cast<long long>(d)) : std::format("{}", d));
		} else if (v.is_bool()) out.emplace_back(k, v.as_bool() ? "true" : "false");
		else if (!v.is_null()) out.emplace_back(k, v.dump());
	}
	return out;
}

} // namespace

// ---------------------------------------------------------------------------
//  The element
// ---------------------------------------------------------------------------

std::optional<PickedElement> parse_element(const Json& v) {
	if (!v.is_object() || !v["chain"].is_array() || v["chain"].size() == 0) return std::nullopt;
	PickedElement e;
	e.url = v["url"].as_string();
	e.title = v["title"].as_string();
	for (const Json& s : v["chain"].items()) {
		NodeStep step;
		step.tag = lower(s["tag"].as_string());
		if (step.tag.empty()) continue;
		step.id = s["id"].as_string();
		for (const Json& c : s["classes"].items())
			if (c.is_string() && !c.as_string().empty()) step.classes.push_back(c.as_string());
		step.attrs = string_pairs(s["attrs"]);
		step.nth = std::max(1, s["nth"].as_int(1));
		step.same = std::max(1, s["same"].as_int(1));
		step.id_unique = s["id_unique"].as_bool();
		step.testid_unique = s["testid_unique"].as_bool();
		e.chain.push_back(std::move(step));
	}
	if (e.chain.empty()) return std::nullopt;
	e.text = v["text"].as_string();
	e.outer_html = v["html"].as_string();
	e.styles = string_pairs(v["styles"]);
	e.rect = { v["rect"]["x"].as_number(), v["rect"]["y"].as_number(), v["rect"]["width"].as_number(), v["rect"]["height"].as_number() };
	e.scroll_x = v["scrollX"].as_number();
	e.scroll_y = v["scrollY"].as_number();
	e.device_pixel_ratio = v["dpr"].as_number(1.0);
	for (const Json& f : v["frameworks"].items()) {
		if (!f.is_object()) continue;
		FrameworkInfo info;
		info.framework = f["framework"].as_string();
		if (info.framework.empty()) continue;
		info.component = f["component"].as_string();
		info.selector = f["selector"].as_string();
		info.file = f["file"].as_string();
		info.line = f["line"].as_int();
		info.column = f["column"].as_int();
		info.stack = f["stack"].as_string();
		info.owner = f["owner"].as_bool();
		info.inputs = string_pairs(f["inputs"]);
		info.template_url = f["templateUrl"].as_string();
		e.frameworks.push_back(std::move(info));
	}
	return e;
}

bool generated_class(std::string_view c) {
	if (c.empty() || c.size() > 40) return true;
	for (std::string_view p : { "ng-", "_ng", "cdk-focused", "cdk-mouse-focused", "css-", "sc-", "jsx-", "svelte-", "data-v-", "is-hovered", "hover:", "focus:" })
		if (c.starts_with(p)) return true;
	if (c.find_first_of("[]:/@!%") != std::string_view::npos) return true;
	// CSS modules / hashed names: a part after the last '_' of 5+ characters with digits and letters ("title__x1Y2z")
	if (const size_t u = c.find_last_of('_'); u != std::string_view::npos && u + 1 < c.size()) {
		const std::string_view tail = c.substr(u + 1);
		const bool digit = std::any_of(tail.begin(), tail.end(), [](char ch) { return is_digit(ch); });
		const bool alpha = std::any_of(tail.begin(), tail.end(), [](char ch) { return std::isalpha(static_cast<unsigned char>(ch)); });
		if (tail.size() >= 5 && digit && alpha) return true;
	}
	// a long run of digits: a counter
	int run = 0;
	for (char ch : c) {
		run = is_digit(ch) ? run + 1 : 0;
		if (run >= 3) return true;
	}
	return false;
}

bool generated_id(std::string_view id) {
	if (id.empty()) return true;
	if (id.find(':') != std::string_view::npos || id.find("\xC2\xAB") != std::string_view::npos) return true; // React useId
	if (std::all_of(id.begin(), id.end(), [](char ch) { return is_digit(ch); })) return true;
	for (std::string_view p : { "ember", "ext-", "mat-", "cdk-", "radix-", "headlessui-", "react-select-", "downshift-" })
		if (id.starts_with(p) && is_digit(id.back())) return true;
	int run = 0;
	for (char ch : id) {
		run = is_digit(ch) ? run + 1 : 0;
		if (run >= 4) return true;
	}
	return false;
}

std::string element_label(const NodeStep& step) {
	std::string out = "<" + step.tag;
	if (!step.id.empty() && !generated_id(step.id)) out += "#" + step.id;
	else if (const auto classes = stable_classes(step, 1); !classes.empty()) out += "." + classes.front();
	return out + ">";
}

std::string build_selector(const std::vector<NodeStep>& chain) {
	if (chain.empty()) return {};
	const NodeStep& e = chain.front();
	if (e.id_unique && !generated_id(e.id)) return "#" + css_ident(e.id);
	if (const auto* t = test_attr(e); t && e.testid_unique) return "[" + t->first + "=" + css_string(t->second) + "]";
	std::vector<std::string> steps;
	for (size_t i = 0; i < chain.size() && steps.size() < 5; ++i) {
		const NodeStep& s = chain[i];
		if (s.tag == "html") break;
		if (i > 0) {
			if (s.id_unique && !generated_id(s.id)) {
				steps.push_back("#" + css_ident(s.id));
				break;
			}
			if (const auto* t = test_attr(s); t && s.testid_unique) {
				steps.push_back("[" + t->first + "=" + css_string(t->second) + "]");
				break;
			}
			if (s.tag == "body") {
				steps.push_back("body");
				break;
			}
		}
		std::string piece = css_ident(s.tag);
		for (const std::string& c : stable_classes(s, 2)) piece += "." + css_ident(c);
		if (s.same > 1) piece += std::format(":nth-of-type({})", s.nth);
		steps.push_back(std::move(piece));
		// a custom element (an Angular / web component host) anchors the path well enough
		if (i > 0 && s.tag.find('-') != std::string::npos) break;
	}
	std::reverse(steps.begin(), steps.end());
	std::string out;
	for (const std::string& s : steps) out += (out.empty() ? "" : " > ") + s;
	return out;
}

std::string full_path_selector(const std::vector<NodeStep>& chain) {
	std::vector<std::string> steps;
	for (const NodeStep& s : chain) {
		if (s.tag == "html") break;
		if (s.tag == "body") {
			steps.push_back("body");
			break;
		}
		steps.push_back(s.same > 1 ? std::format("{}:nth-of-type({})", css_ident(s.tag), s.nth) : css_ident(s.tag));
	}
	std::reverse(steps.begin(), steps.end());
	std::string out;
	for (const std::string& s : steps) out += (out.empty() ? "" : " > ") + s;
	return out;
}

// ---------------------------------------------------------------------------
//  Source candidates
// ---------------------------------------------------------------------------

std::string normalize_source_path(std::string_view p) {
	std::string s(trim(p));
	if (s.starts_with("webpack://")) {
		const size_t slash = s.find('/', 10);
		s = slash == std::string::npos ? std::string() : s.substr(slash + 1);
	} else if (s.starts_with("file://")) {
		s = s.substr(7);
		if (s.size() > 3 && s[0] == '/' && std::isalpha(static_cast<unsigned char>(s[1])) && s[2] == ':') s = s.substr(1); // /C:/x
	} else if (s.starts_with("http://") || s.starts_with("https://")) {
		const size_t slash = s.find('/', s.find("//") + 2);
		s = slash == std::string::npos ? std::string() : s.substr(slash);
	}
	if (const size_t q = s.find_first_of("?#"); q != std::string::npos) s.resize(q);
	std::replace(s.begin(), s.end(), '\\', '/');
	if (s.starts_with("/@fs/")) s = s.substr(4);
	while (s.starts_with("./")) s = s.substr(2);
	// a path of the dev server ("/src/app/x.ts"): relative to the project, not the disk's root
	const bool windows_abs = s.size() > 2 && s[1] == ':';
	if (!windows_abs && s.starts_with("/")) {
		static const char* const kProjectDirs[] = { "/src/", "/app/", "/apps/", "/lib/", "/libs/", "/pages/", "/components/", "/projects/", "/packages/" };
		for (const char* d : kProjectDirs)
			if (s.starts_with(d)) return s.substr(1);
	}
	return s;
}

std::optional<SourceCandidate> frame_from_stack(std::string_view stack) {
	static const std::regex kFrame(R"(((?:https?|file|webpack):\/\/[^\s()]+?|\/[^\s()]+?):(\d+):(\d+)\)?\s*$)");
	for (std::string_view line : split_lines(stack)) {
		line = trim(line);
		if (line.empty()) continue;
		const std::string text(line);
		std::smatch m;
		if (!std::regex_search(text, m, kFrame)) continue;
		const std::string url = m[1].str();
		bool skip = false;
		for (const char* bad : { "node_modules", "/.vite/deps/", "react-dom", "react_jsx", "jsx-runtime", "jsx-dev-runtime", "/chunk-", "react-stack-top-frame",
				 "<anonymous>", "zone.js", "polyfills", "vendor" })
			skip = skip || url.find(bad) != std::string::npos;
		if (skip) continue;
		SourceCandidate c;
		c.framework = "react";
		c.file = normalize_source_path(url);
		c.line = std::atoi(m[2].str().c_str());
		c.column = std::atoi(m[3].str().c_str());
		c.confidence = 0.75;
		c.why = "creation stack";
		if (c.file.empty()) continue;
		return c;
	}
	return std::nullopt;
}

std::vector<SourceCandidate> source_candidates(const PickedElement& element) {
	std::vector<SourceCandidate> out;
	for (const FrameworkInfo& f : element.frameworks) {
		SourceCandidate c;
		c.framework = f.framework;
		c.component = f.component;
		if (!f.file.empty()) {
			c.file = normalize_source_path(f.file);
			c.line = f.line;
			c.column = f.column;
			if (f.framework == "vue") c.confidence = f.line > 0 ? 0.9 : 0.8;
			else c.confidence = f.line > 0 ? (f.owner ? 0.8 : 0.95) : 0.7;
			if (f.framework == "react") c.why = f.owner ? "React component source" : "React _debugSource";
			else if (f.framework == "vue") c.why = "Vue component file (__file)";
			else if (f.framework == "svelte") c.why = "Svelte __svelte_meta";
			else c.why = "source attribute";
		} else if (!f.stack.empty()) {
			auto s = frame_from_stack(f.stack);
			if (!s) continue;
			c = *s;
			c.component = f.component;
		} else if (f.framework == "angular") {
			c.selector = f.selector;
			c.confidence = f.owner ? 0.6 : 0.55;
			c.why = "Angular component " + (f.component.empty() ? std::string("<") + f.selector + ">" : f.component) +
				(f.selector.empty() ? std::string() : " <" + f.selector + ">");
		} else {
			continue;
		}
		if (!c.file.empty() || c.framework == "angular") out.push_back(std::move(c));
	}
	std::stable_sort(out.begin(), out.end(), [](const SourceCandidate& a, const SourceCandidate& b) { return a.confidence > b.confidence; });
	std::vector<SourceCandidate> unique;
	for (SourceCandidate& c : out) {
		const bool dup = std::any_of(unique.begin(), unique.end(), [&](const SourceCandidate& u) {
			return u.file == c.file && u.line == c.line && u.component == c.component;
		});
		if (!dup) unique.push_back(std::move(c));
	}
	return unique;
}

int locate_in_template(std::string_view text, const PickedElement& element, int from_line) {
	if (element.chain.empty()) return 0;
	const NodeStep& e = element.chain.front();
	const std::vector<std::string_view> lines = split_lines(text);
	const std::string open = "<" + e.tag;
	std::string snippet(trim(element.text.substr(0, std::min<size_t>(element.text.size(), 40))));
	if (const size_t nl = snippet.find('\n'); nl != std::string::npos) snippet.resize(nl);
	const auto* testid = test_attr(e);
	const auto classes = stable_classes(e, 4);
	int best = 0, best_score = 0, text_line = 0;
	for (size_t i = static_cast<size_t>(std::max(1, from_line) - 1); i < lines.size(); ++i) {
		const std::string_view line = lines[i];
		if (!snippet.empty() && snippet.size() >= 3 && text_line == 0 && line.find(snippet) != std::string_view::npos) text_line = static_cast<int>(i) + 1;
		size_t at = 0;
		bool opens = false;
		while ((at = line.find(open, at)) != std::string_view::npos) {
			const size_t after = at + open.size();
			if (after >= line.size() || !(std::isalnum(static_cast<unsigned char>(line[after])) || line[after] == '-')) {
				opens = true;
				break;
			}
			at = after;
		}
		if (!opens) continue;
		// the opening tag (its attributes may go over a few lines) and the text right after it
		std::string window;
		for (size_t j = i; j < lines.size() && j < i + 8; ++j) window.append(j == i ? line.substr(at) : lines[j]).push_back('\n');
		const size_t close = window.find('>');
		const std::string attrs = window.substr(0, close == std::string::npos ? window.size() : close);
		const size_t text_end = close == std::string::npos ? std::string::npos : window.find('<', close);
		const std::string after = close == std::string::npos ? std::string() : window.substr(close + 1, text_end == std::string::npos ? std::string::npos : text_end - close - 1);
		int score = 1;
		if (!e.id.empty() && (attrs.find("id=\"" + e.id + "\"") != std::string::npos || attrs.find("id='" + e.id + "'") != std::string::npos)) score += 4;
		if (testid && attrs.find(testid->second) != std::string::npos) score += 4;
		for (const std::string& c : classes) {
			const size_t pos = attrs.find(c);
			if (pos == std::string::npos) continue;
			const bool word = (pos == 0 || !(std::isalnum(static_cast<unsigned char>(attrs[pos - 1])) || attrs[pos - 1] == '-')) &&
				(pos + c.size() >= attrs.size() || !(std::isalnum(static_cast<unsigned char>(attrs[pos + c.size()])) || attrs[pos + c.size()] == '-'));
			if (word) score += 2;
		}
		if (snippet.size() >= 3 && after.find(snippet) != std::string::npos) score += 3;
		if (score > best_score) {
			best_score = score;
			best = static_cast<int>(i) + 1;
		}
	}
	if (best_score <= 1 && text_line > 0) return text_line;
	return best;
}

std::string template_url_of(std::string_view source) {
	static const std::regex kUrl(R"(templateUrl\s*:\s*['"`]([^'"`]+)['"`])");
	const std::string s(source);
	std::smatch m;
	return std::regex_search(s, m, kUrl) ? m[1].str() : std::string();
}

std::vector<std::string> style_urls_of(std::string_view source) {
	static const std::regex kBlock(R"(styleUrls?\s*:\s*(\[[^\]]*\]|['"`][^'"`]+['"`]))");
	static const std::regex kQuoted(R"(['"`]([^'"`]+)['"`])");
	const std::string s(source);
	std::vector<std::string> out;
	std::smatch m;
	if (!std::regex_search(s, m, kBlock)) return out;
	const std::string block = m[1].str();
	for (auto it = std::sregex_iterator(block.begin(), block.end(), kQuoted); it != std::sregex_iterator(); ++it) out.push_back((*it)[1].str());
	return out;
}

int inline_template_line(std::string_view source) {
	static const std::regex kTemplate(R"(\btemplate\s*:\s*[`'"])");
	const std::vector<std::string_view> lines = split_lines(source);
	for (size_t i = 0; i < lines.size(); ++i) {
		const std::string line(lines[i]);
		if (std::regex_search(line, kTemplate)) return static_cast<int>(i) + 1;
	}
	return 0;
}

// ---------------------------------------------------------------------------
//  Source maps
// ---------------------------------------------------------------------------

namespace {
int base64_value(char c) {
	if (c >= 'A' && c <= 'Z') return c - 'A';
	if (c >= 'a' && c <= 'z') return c - 'a' + 26;
	if (c >= '0' && c <= '9') return c - '0' + 52;
	if (c == '+') return 62;
	if (c == '/') return 63;
	return -1;
}
// one VLQ value of `s` from `i`; false at a malformed one
bool read_vlq(std::string_view s, size_t& i, int& out) {
	int result = 0, shift = 0;
	for (;;) {
		if (i >= s.size()) return false;
		const int d = base64_value(s[i++]);
		if (d < 0) return false;
		result += (d & 31) << shift;
		shift += 5;
		if (!(d & 32)) break;
		if (shift > 30) return false;
	}
	out = (result & 1) ? -(result >> 1) : (result >> 1);
	return true;
}
} // namespace

std::optional<SourceMap> SourceMap::parse(std::string_view json) {
	auto v = Json::parse(json);
	if (!v || !v->is_object() || !(*v)["mappings"].is_string()) return std::nullopt;
	SourceMap map;
	const std::string root = (*v)["sourceRoot"].as_string();
	for (const Json& s : (*v)["sources"].items()) {
		std::string src = s.as_string();
		if (!root.empty() && !src.starts_with("/") && src.find("://") == std::string::npos) src = root + (root.ends_with("/") ? "" : "/") + src;
		map.sources_.push_back(std::move(src));
	}
	const std::string& mappings = (*v)["mappings"].as_string();
	int source = 0, source_line = 0, source_column = 0;
	map.lines_.emplace_back();
	int column = 0;
	size_t i = 0;
	while (i < mappings.size()) {
		const char c = mappings[i];
		if (c == ';') {
			map.lines_.emplace_back();
			column = 0;
			++i;
			continue;
		}
		if (c == ',') {
			++i;
			continue;
		}
		int fields[5] = {};
		int n = 0;
		while (i < mappings.size() && mappings[i] != ',' && mappings[i] != ';' && n < 5) {
			if (!read_vlq(mappings, i, fields[n])) return std::nullopt;
			++n;
		}
		column += fields[0];
		Segment seg;
		seg.column = column;
		if (n >= 4) {
			source += fields[1];
			source_line += fields[2];
			source_column += fields[3];
			seg.source = source;
			seg.line = source_line;
			seg.source_column = source_column;
		}
		map.lines_.back().push_back(seg);
	}
	return map;
}

std::optional<SourceMap::Position> SourceMap::lookup(int line, int column) const {
	if (line < 1 || static_cast<size_t>(line) > lines_.size()) return std::nullopt;
	const auto& segs = lines_[static_cast<size_t>(line - 1)];
	const Segment* found = nullptr;
	for (const Segment& s : segs) {
		if (s.column > column) break;
		if (s.source >= 0) found = &s;
	}
	if (!found && !segs.empty() && segs.front().source >= 0) found = &segs.front();
	if (!found || found->source < 0 || static_cast<size_t>(found->source) >= sources_.size()) return std::nullopt;
	return Position{ sources_[static_cast<size_t>(found->source)], found->line + 1, found->source_column };
}

std::string source_map_url(std::string_view script) {
	const size_t at = script.rfind("sourceMappingURL=");
	if (at == std::string_view::npos) return {};
	size_t end = at + 17;
	while (end < script.size() && !std::isspace(static_cast<unsigned char>(script[end])) && script[end] != '*') ++end;
	return std::string(script.substr(at + 17, end - at - 17));
}

std::string resolve_url(std::string_view base, std::string_view rel) {
	if (rel.find("://") != std::string_view::npos || rel.starts_with("data:")) return std::string(rel);
	const size_t scheme = base.find("://");
	if (rel.starts_with("//")) return std::string(scheme == std::string_view::npos ? std::string_view("http:") : base.substr(0, scheme + 1)) + std::string(rel);
	const size_t host_end = scheme == std::string_view::npos ? 0 : base.find('/', scheme + 3);
	const std::string origin(base.substr(0, host_end == std::string_view::npos ? base.size() : host_end));
	if (rel.starts_with("/")) return origin + std::string(rel);
	std::string_view path = host_end == std::string_view::npos ? std::string_view("/") : base.substr(host_end);
	if (const size_t q = path.find_first_of("?#"); q != std::string_view::npos) path = path.substr(0, q);
	std::vector<std::string> parts;
	auto push_parts = [&parts](std::string_view p, bool drop_last) {
		size_t start = 0;
		std::vector<std::string_view> pieces;
		while (start <= p.size()) {
			size_t slash = p.find('/', start);
			if (slash == std::string_view::npos) slash = p.size();
			pieces.push_back(p.substr(start, slash - start));
			if (slash == p.size()) break;
			start = slash + 1;
		}
		if (drop_last && !pieces.empty()) pieces.pop_back();
		for (std::string_view piece : pieces) {
			if (piece.empty() || piece == ".") continue;
			if (piece == "..") {
				if (!parts.empty()) parts.pop_back();
			} else parts.emplace_back(piece);
		}
	};
	push_parts(path, true);
	push_parts(rel, false);
	std::string out = origin;
	for (const std::string& p : parts) out += "/" + p;
	return out;
}

// ---------------------------------------------------------------------------
//  Console and network
// ---------------------------------------------------------------------------

namespace {
std::string remote_object_text(const Json& o) {
	if (o["value"].is_string()) return o["value"].as_string();
	if (o.has("value") && !o["value"].is_null()) return o["value"].dump();
	if (o["unserializableValue"].is_string()) return o["unserializableValue"].as_string();
	if (o["description"].is_string()) return o["description"].as_string();
	return o["type"].as_string();
}
std::string stack_text(const Json& stack) {
	std::string out;
	int n = 0;
	for (const Json& f : stack["callFrames"].items()) {
		if (++n > 12) break;
		const std::string fn = f["functionName"].as_string();
		out += std::format("at {} ({}:{}:{})\n", fn.empty() ? "<anonymous>" : fn, f["url"].as_string(), f["lineNumber"].as_int() + 1, f["columnNumber"].as_int() + 1);
	}
	return out;
}
void first_frame(const Json& stack, ConsoleEntry& e) {
	for (const Json& f : stack["callFrames"].items()) {
		if (f["url"].as_string().empty()) continue;
		e.url = f["url"].as_string();
		e.line = f["lineNumber"].as_int() + 1;
		e.column = f["columnNumber"].as_int() + 1;
		return;
	}
}
} // namespace

std::optional<ConsoleEntry> console_entry(const std::string& method, const Json& params) {
	ConsoleEntry e;
	if (method == "Runtime.consoleAPICalled") {
		e.level = params["type"].as_string();
		if (e.level == "warning" || e.level == "warn") e.level = "warning";
		else if (e.level == "assert") e.level = "error";
		for (const Json& a : params["args"].items()) e.text += (e.text.empty() ? "" : " ") + remote_object_text(a);
		e.stack = stack_text(params["stackTrace"]);
		first_frame(params["stackTrace"], e);
	} else if (method == "Runtime.exceptionThrown") {
		const Json& d = params["exceptionDetails"];
		e.level = "exception";
		std::string description = d["exception"]["description"].as_string();
		if (description.empty()) description = d["text"].as_string();
		const size_t nl = description.find('\n');
		e.text = description.substr(0, nl);
		if (e.text.empty()) e.text = d["text"].as_string();
		e.stack = stack_text(d["stackTrace"]);
		if (e.stack.empty() && nl != std::string::npos) e.stack = description.substr(nl + 1);
		e.url = d["url"].as_string();
		e.line = d["lineNumber"].as_int() + 1;
		e.column = d["columnNumber"].as_int() + 1;
		if (e.url.empty()) first_frame(d["stackTrace"], e);
	} else if (method == "Log.entryAdded") {
		const Json& entry = params["entry"];
		e.level = entry["level"].as_string();
		e.text = entry["text"].as_string();
		e.url = entry["url"].as_string();
		e.line = entry["lineNumber"].as_int() + (entry.has("lineNumber") ? 1 : 0);
		e.stack = stack_text(entry["stackTrace"]);
		if (entry["source"].as_string() == "network") e.level = "network";
	} else {
		return std::nullopt;
	}
	if (e.text.size() > 2000) e.text = e.text.substr(0, 2000) + "…";
	return e;
}

std::string errors_markdown(const std::vector<ConsoleEntry>& console, const std::vector<NetworkFailure>& network, const std::string& page_url) {
	std::string out = "**Browser errors**" + (page_url.empty() ? std::string() : " (page: " + page_url + ")") + "\n";
	int n = 0;
	for (auto it = console.rbegin(); it != console.rend() && n < 15; ++it, ++n) {
		const ConsoleEntry& e = *it;
		out += std::format("- `{}` {}", e.level, e.text);
		if (!e.source.empty()) out += std::format(" — at `{}`", e.source);
		if (!e.url.empty()) out += std::format(" ({}:{}:{})", e.url, e.line, e.column);
		out += "\n";
		if (!e.stack.empty()) {
			std::string stack;
			int lines = 0;
			for (std::string_view l : split_lines(e.stack)) {
				if (trim(l).empty()) continue;
				if (++lines > 6) break;
				stack += "  " + std::string(trim(l)) + "\n";
			}
			if (!stack.empty()) out += "  ```\n" + stack + "  ```\n";
		}
	}
	if (!network.empty()) {
		out += "\n**Failed requests**\n";
		n = 0;
		for (auto it = network.rbegin(); it != network.rend() && n < 15; ++it, ++n)
			out += std::format("- {} {} → {}{}\n", it->method.empty() ? "GET" : it->method, it->url, it->error, it->type.empty() ? "" : " (" + it->type + ")");
	}
	return out;
}

// ---------------------------------------------------------------------------
//  The composer's chip and block
// ---------------------------------------------------------------------------

std::string chip_label(const PickedElement& element, const std::vector<SourceCandidate>& candidates) {
	std::string out = element.chain.empty() ? std::string("<element>") : element_label(element.chain.front());
	for (const SourceCandidate& c : candidates) {
		if (c.file.empty()) continue;
		out += " \xC2\xB7 " + base_name(c.file);
		if (c.line > 0) out += ":" + std::to_string(c.line);
		return out;
	}
	for (const SourceCandidate& c : candidates)
		if (!c.component.empty()) return out + " \xC2\xB7 " + c.component;
	return out;
}

std::string context_markdown(const PickedElement& e, const std::vector<SourceCandidate>& candidates, const std::string& project_root) {
	auto shown = [&project_root](const std::string& file) {
		if (!project_root.empty()) {
			std::string root = project_root;
			if (!root.ends_with("/")) root += "/";
			if (file.starts_with(root)) return file.substr(root.size());
		}
		return file;
	};
	std::string out = "**Element picked in the browser**";
	if (!e.url.empty()) out += " (" + e.url + ")";
	out += "\n";
	if (!e.chain.empty()) {
		std::string text = e.text.size() > 80 ? e.text.substr(0, 80) + "…" : e.text;
		out += "- Element: `" + element_label(e.chain.front()) + "`" + (text.empty() ? std::string() : " — \"" + text + "\"") + "\n";
	}
	if (!e.selector.empty()) out += "- Selector: `" + e.selector + "`\n";
	out += std::format("- Box: {:.0f}×{:.0f} at ({:.0f}, {:.0f})\n", e.rect.width, e.rect.height, e.rect.x + e.scroll_x, e.rect.y + e.scroll_y);
	if (!e.styles.empty()) {
		out += "- Styles: ";
		bool first = true;
		for (const auto& [k, v] : e.styles) {
			out += (first ? "" : "; ") + k + ": " + v;
			first = false;
		}
		out += "\n";
	}
	for (const FrameworkInfo& f : e.frameworks) {
		if (f.framework != "angular" || f.inputs.empty()) continue;
		out += "- Inputs of " + (f.component.empty() ? std::string("the component") : f.component) + ": ";
		bool first = true;
		for (const auto& [k, v] : f.inputs) {
			out += (first ? "" : ", ") + k + " = " + (v.size() > 60 ? v.substr(0, 60) + "…" : v);
			first = false;
		}
		out += "\n";
	}
	if (!candidates.empty()) {
		out += "- Source (best first):\n";
		int n = 0;
		for (const SourceCandidate& c : candidates) {
			if (++n > 6) break;
			std::string where = c.file.empty() ? std::string("(not found in the workspace)") : "`" + shown(c.file) + (c.line > 0 ? ":" + std::to_string(c.line) : std::string()) + "`";
			out += std::format("  - {} — {}{} (confidence {:.0f}%)\n", where, c.why.empty() ? c.framework : c.why,
				c.component.empty() || c.why.find(c.component) != std::string::npos ? std::string() : " " + c.component, c.confidence * 100.0);
		}
	}
	if (!e.outer_html.empty()) out += "\n```html\n" + e.outer_html + "\n```\n";
	return out;
}

// ---------------------------------------------------------------------------
//  The page helper
// ---------------------------------------------------------------------------

const char* page_helper_js() {
	return R"JS(function () {
  const el = this;
  const out = { url: location.href, title: document.title, chain: [], frameworks: [] };
  const testAttrs = ['data-testid', 'data-test', 'data-cy', 'data-qa'];
  const keep = testAttrs.concat(['name', 'role', 'aria-label', 'type', 'for', 'placeholder']);
  const esc = (s) => (window.CSS && CSS.escape) ? CSS.escape(s) : String(s).replace(/([^a-zA-Z0-9_-])/g, '\\$1');
  let e = el, depth = 0;
  while (e && e.nodeType === 1 && depth < 16) {
    const step = { tag: e.tagName.toLowerCase(), id: e.id || '', classes: Array.from(e.classList || []).slice(0, 10), attrs: {}, nth: 1, same: 1 };
    for (const a of keep) { const v = e.getAttribute(a); if (v !== null && v.length < 120) step.attrs[a] = v; }
    const p = e.parentElement;
    if (p) { const sib = Array.from(p.children).filter((c) => c.tagName === e.tagName); step.same = sib.length; step.nth = sib.indexOf(e) + 1; }
    if (step.id) { try { step.id_unique = document.querySelectorAll('#' + esc(step.id)).length === 1; } catch (x) {} }
    for (const a of testAttrs) {
      if (step.attrs[a] === undefined) continue;
      try { step.testid_unique = document.querySelectorAll('[' + a + '="' + step.attrs[a].replace(/"/g, '\\"') + '"]').length === 1; } catch (x) {}
      break;
    }
    out.chain.push(step);
    e = e.parentElement; depth++;
  }
  out.text = String(el.innerText || el.textContent || '').replace(/\s+/g, ' ').trim().slice(0, 160);
  let html = el.outerHTML || '';
  if (html.length > 1500) html = html.slice(0, 1500) + '…';
  out.html = html;
  const cs = getComputedStyle(el);
  const props = ['display', 'position', 'width', 'height', 'margin', 'padding', 'font-family', 'font-size', 'font-weight', 'line-height',
    'color', 'background-color', 'text-align', 'border', 'border-radius', 'gap', 'flex-direction', 'justify-content', 'align-items', 'box-shadow', 'opacity'];
  out.styles = {};
  for (const p of props) {
    const v = cs.getPropertyValue(p);
    const plain = { position: 'static', 'text-align': 'start', opacity: '1', 'flex-direction': 'row', 'justify-content': 'normal', 'align-items': 'normal' };
    if (plain[p] === v || ((p === 'flex-direction' || p === 'justify-content' || p === 'align-items' || p === 'gap') && !/flex|grid/.test(cs.display))) continue;
    if (v && v !== 'none' && v !== 'normal' && v !== 'auto' && v !== '0px' && v !== 'rgba(0, 0, 0, 0)' && !v.startsWith('0px none')) out.styles[p] = v;
  }
  const r = el.getBoundingClientRect();
  out.rect = { x: r.x, y: r.y, width: r.width, height: r.height };
  out.scrollX = window.scrollX; out.scrollY = window.scrollY; out.dpr = window.devicePixelRatio;
  const short = (v) => {
    try {
      if (typeof v === 'function') { try { if (v.length === 0 && Object.getOwnPropertySymbols(v).length) v = v(); else return '[function]'; } catch (x) { return '[function]'; } }
      if (v === undefined) return 'undefined';
      const s = typeof v === 'string' ? JSON.stringify(v) : JSON.stringify(v);
      return s === undefined ? String(v) : (s.length > 120 ? s.slice(0, 120) + '…' : s);
    } catch (x) { return String(v); }
  };
  // Angular (dev mode: the ng global)
  try {
    const ng = window.ng;
    if (ng && ng.getOwningComponent) {
      const describe = (c, owner) => {
        const ctor = c && c.constructor; const def = ctor && ctor.ɵcmp;
        let sel = '';
        if (def && def.selectors && def.selectors[0]) sel = def.selectors[0].filter((s) => typeof s === 'string' && s).join('');
        const info = { framework: 'angular', component: ctor ? ctor.name : '', selector: sel, owner: owner, inputs: {} };
        if (def && def.inputs) {
          for (const n of Object.keys(def.inputs).slice(0, 12)) {
            const prop = Array.isArray(def.inputs[n]) ? def.inputs[n][0] : def.inputs[n];
            info.inputs[n] = short(c[typeof prop === 'string' ? prop : n]);
          }
        }
        return info;
      };
      const own = ng.getComponent ? ng.getComponent(el) : null;
      if (own) out.frameworks.push(describe(own, false));
      const owner = ng.getOwningComponent(el);
      if (owner && owner !== own) out.frameworks.push(describe(owner, true));
    } else if (el.closest) {
      // a production build: the _nghost attribute of the component's host element
      let n = el, i = 0;
      while (n && i < 30) {
        if (n.getAttributeNames && n.getAttributeNames().some((a) => a.startsWith('_nghost-'))) {
          out.frameworks.push({ framework: 'angular', component: '', selector: n.tagName.toLowerCase(), owner: n !== el });
          break;
        }
        n = n.parentElement; i++;
      }
    }
  } catch (x) {}
  // React (the fiber of the element: _debugSource up to React 18, _debugStack since 19)
  try {
    let node = el, key = null;
    for (let i = 0; node && i < 4 && !key; i++) {
      key = Object.keys(node).find((k) => k.startsWith('__reactFiber$') || k.startsWith('__reactInternalInstance$'));
      if (!key) node = node.parentElement;
    }
    if (key) {
      const fiber = node[key];
      const info = { framework: 'react', component: '', owner: node !== el };
      if (fiber._debugSource) { info.file = fiber._debugSource.fileName; info.line = fiber._debugSource.lineNumber; info.column = fiber._debugSource.columnNumber || 0; }
      if (fiber._debugStack && fiber._debugStack.stack) info.stack = String(fiber._debugStack.stack).slice(0, 3000);
      let f = fiber.return, n = 0;
      while (f && n < 60) {
        const t = f.type;
        if (t && typeof t !== 'string') {
          const name = t.displayName || t.name || (t.render && (t.render.displayName || t.render.name)) || (t.type && (t.type.displayName || t.type.name));
          if (name) { info.component = name; break; }
        }
        f = f.return; n++;
      }
      out.frameworks.push(info);
      if (f && f._debugSource) out.frameworks.push({ framework: 'react', component: info.component, file: f._debugSource.fileName, line: f._debugSource.lineNumber, owner: true });
    }
  } catch (x) {}
  // Vue 3 (__vueParentComponent) / Vue 2 (__vue__)
  try {
    let node = el, i = 0;
    while (node && i < 30 && !node.__vueParentComponent && !node.__vue__) { node = node.parentElement; i++; }
    if (node && node.__vueParentComponent) {
      const t = node.__vueParentComponent.type || {};
      out.frameworks.push({ framework: 'vue', component: t.__name || t.name || '', file: t.__file || '', owner: true });
    } else if (node && node.__vue__) {
      const o = node.__vue__.$options || {};
      out.frameworks.push({ framework: 'vue', component: o.name || o._componentTag || '', file: o.__file || '', owner: true });
    }
  } catch (x) {}
  // Svelte (__svelte_meta.loc; Svelte 4 counts lines from 0 and gives `char`)
  try {
    let node = el, i = 0;
    while (node && i < 30 && !node.__svelte_meta) { node = node.parentElement; i++; }
    if (node && node.__svelte_meta && node.__svelte_meta.loc) {
      const l = node.__svelte_meta.loc;
      out.frameworks.push({ framework: 'svelte', file: l.file, line: (l.line || 0) + (l.char !== undefined ? 1 : 0), column: l.column || 0, owner: node !== el });
    }
  } catch (x) {}
  // source attributes (react-dev-inspector, vite-plugin-vue-inspector, data-source)
  try {
    let node = el, i = 0;
    while (node && node.getAttribute && i < 8) {
      const g = (a) => node.getAttribute(a);
      const insp = g('data-inspector-relative-path');
      if (insp) { out.frameworks.push({ framework: 'attribute', file: insp, line: +(g('data-inspector-line') || 0), column: +(g('data-inspector-column') || 0), owner: node !== el }); break; }
      const v = g('data-v-inspector') || g('data-source') || g('data-source-file') || g('data-src-file') || g('data-file');
      if (v) {
        const m = /^(.*?)(?::(\d+))?(?::(\d+))?$/.exec(v);
        out.frameworks.push({ framework: 'attribute', file: m[1], line: +(m[2] || g('data-line') || 0), column: +(m[3] || 0), owner: node !== el });
        break;
      }
      node = node.parentElement; i++;
    }
  } catch (x) {}
  return out;
})JS";
}

} // namespace ed::browser
