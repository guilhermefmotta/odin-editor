#include "flow/flow_yaml.hpp"

#include <cctype>
#include <cstdlib>
#include <format>
#include <vector>

namespace ed::flow {

namespace {

struct Line {
	int number = 0;   // 1-based
	int indent = 0;   // spaces before the content
	std::string text; // the content, comment removed, trailing spaces trimmed
	std::string raw;  // the whole line as written (block scalars)
	bool blank = false;
};

std::string trim(std::string_view s) {
	size_t a = 0, b = s.size();
	while (a < b && (s[a] == ' ' || s[a] == '\t')) ++a;
	while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r')) --b;
	return std::string(s.substr(a, b - a));
}

// the line without its comment: a '#' at the start or after a space, outside quotes
std::string strip_comment(std::string_view s) {
	char quote = 0;
	for (size_t i = 0; i < s.size(); ++i) {
		const char c = s[i];
		if (quote) {
			if (quote == '"' && c == '\\') ++i;
			else if (c == quote) quote = 0;
			continue;
		}
		if ((c == '"' || c == '\'') && (i == 0 || s[i - 1] == ' ' || s[i - 1] == '[' || s[i - 1] == '{' || s[i - 1] == ',' || s[i - 1] == ':' || s[i - 1] == '-')) quote = c;
		else if (c == '#' && (i == 0 || s[i - 1] == ' ' || s[i - 1] == '\t')) return std::string(s.substr(0, i));
	}
	return std::string(s);
}

Json scalar(const std::string& text) {
	if (text.empty() || text == "~" || text == "null" || text == "Null" || text == "NULL") return Json();
	if (text == "true" || text == "True" || text == "TRUE") return Json(true);
	if (text == "false" || text == "False" || text == "FALSE") return Json(false);
	const char c = text[0];
	if (std::isdigit(static_cast<unsigned char>(c)) || ((c == '-' || c == '+' || c == '.') && text.size() > 1)) {
		char* end = nullptr;
		const double v = std::strtod(text.c_str(), &end);
		if (end && *end == '\0') return Json(v);
	}
	return Json(text);
}

class Parser {
public:
	Parser(std::vector<Line> lines, YamlError& error) : lines_(std::move(lines)), error_(error) {}

	std::optional<Json> document() {
		skip_blank();
		if (i_ >= lines_.size()) return Json::object();
		if (lines_[i_].text == "---") {
			++i_;
			skip_blank();
		}
		const int indent = i_ < lines_.size() ? lines_[i_].indent : 0;
		Json out = block(indent);
		if (failed_) return std::nullopt;
		skip_blank();
		if (i_ < lines_.size()) {
			if (lines_[i_].text == "---" || lines_[i_].text == "...") return fail(lines_[i_].number, "only one document per file"), std::nullopt;
			fail(lines_[i_].number, "unexpected indentation");
			return std::nullopt;
		}
		return out;
	}

private:
	std::vector<Line> lines_;
	YamlError& error_;
	size_t i_ = 0;
	bool failed_ = false;

	void fail(int line, std::string message) {
		if (failed_) return;
		failed_ = true;
		error_ = { line, std::move(message) };
	}
	void skip_blank() {
		while (i_ < lines_.size() && lines_[i_].blank) ++i_;
	}
	static bool is_item(const std::string& t) { return t == "-" || t.starts_with("- "); }

	// a mapping key: "key: ..." / "key:" (the colon outside quotes and brackets); npos when none
	static size_t key_colon(const std::string& t) {
		if (t.empty() || t[0] == '[' || t[0] == '{') return std::string::npos;
		char quote = 0;
		for (size_t i = 0; i < t.size(); ++i) {
			const char c = t[i];
			if (quote) {
				if (quote == '"' && c == '\\') ++i;
				else if (c == quote) quote = 0;
				continue;
			}
			if (i == 0 && (c == '"' || c == '\'')) {
				quote = c;
				continue;
			}
			if (c == ':' && (i + 1 == t.size() || t[i + 1] == ' ' || t[i + 1] == '\t')) return i;
		}
		return std::string::npos;
	}

	Json block(int indent) {
		skip_blank();
		if (i_ >= lines_.size()) return Json();
		if (is_item(lines_[i_].text)) return sequence(indent);
		return mapping(indent);
	}

	Json sequence(int indent) {
		Json out = Json::array();
		while (!failed_) {
			skip_blank();
			if (i_ >= lines_.size()) break;
			Line& l = lines_[i_];
			if (l.indent < indent) break;
			if (l.indent > indent) {
				fail(l.number, "unexpected indentation");
				break;
			}
			if (!is_item(l.text)) break;
			std::string rest = trim(std::string_view(l.text).substr(1));
			if (rest.empty()) {
				++i_;
				skip_blank();
				if (i_ < lines_.size() && lines_[i_].indent > indent) out.push(block(lines_[i_].indent));
				else out.push(Json());
				continue;
			}
			// "- key: value": a mapping whose first line is the rest, at its column
			const int column = l.indent + static_cast<int>(l.text.size() - rest.size());
			if (key_colon(rest) != std::string::npos) {
				l.indent = column;
				l.text = rest;
				out.push(mapping(column));
				continue;
			}
			if (rest.starts_with("- ")) {
				l.indent = column;
				l.text = rest;
				out.push(sequence(column));
				continue;
			}
			++i_;
			out.push(value(rest, l.number, indent));
		}
		return out;
	}

	Json mapping(int indent) {
		Json out = Json::object();
		while (!failed_) {
			skip_blank();
			if (i_ >= lines_.size()) break;
			const Line& l = lines_[i_];
			if (l.indent < indent) break;
			if (l.indent > indent) {
				fail(l.number, "unexpected indentation");
				break;
			}
			if (is_item(l.text)) break;
			const size_t colon = key_colon(l.text);
			if (colon == std::string::npos) {
				fail(l.number, std::format("expected \"key: value\", found \"{}\"", l.text));
				break;
			}
			std::string key = trim(std::string_view(l.text).substr(0, colon));
			if (key.size() >= 2 && (key[0] == '"' || key[0] == '\'') && key.back() == key[0]) key = key.substr(1, key.size() - 2);
			if (key.starts_with("&") || key.starts_with("*") || key.starts_with("!") || key.starts_with("?")) {
				fail(l.number, "anchors, aliases, tags and complex keys are not supported");
				break;
			}
			if (out.has(key)) {
				fail(l.number, std::format("\"{}\" appears twice", key));
				break;
			}
			const std::string rest = trim(std::string_view(l.text).substr(colon + 1));
			const int number = l.number;
			++i_;
			if (rest.empty()) {
				skip_blank();
				if (i_ < lines_.size() && lines_[i_].indent > indent) out.set(key, block(lines_[i_].indent));
				else if (i_ < lines_.size() && lines_[i_].indent == indent && is_item(lines_[i_].text)) out.set(key, sequence(indent));
				else out.set(key, Json());
			} else {
				out.set(key, value(rest, number, indent));
			}
		}
		return out;
	}

	// a value after "key:" / "- ": a block scalar, a flow collection (maybe over lines), a scalar
	Json value(const std::string& rest, int number, int indent) {
		if (rest[0] == '|' || rest[0] == '>') return block_scalar(rest, number, indent);
		if (rest[0] == '&' || rest[0] == '*' || rest[0] == '!') {
			fail(number, "anchors, aliases and tags are not supported");
			return Json();
		}
		if (rest[0] == '[' || rest[0] == '{') {
			std::string text = rest;
			// a collection over several lines: joined until its brackets close
			while (!balanced(text) && i_ < lines_.size()) {
				if (!lines_[i_].blank) text += " " + lines_[i_].text;
				++i_;
			}
			size_t at = 0;
			Json v = flow(text, at, number);
			skip_spaces(text, at);
			if (!failed_ && at < text.size()) fail(number, std::format("unexpected \"{}\" after the collection", text.substr(at)));
			return v;
		}
		if (rest[0] == '"' || rest[0] == '\'') {
			size_t at = 0;
			std::string s = quoted(rest, at, number);
			skip_spaces(rest, at);
			if (!failed_ && at < rest.size()) fail(number, "text after a quoted string");
			return Json(std::move(s));
		}
		// a plain scalar may go on over more indented lines (folded with spaces)
		std::string text = rest;
		while (i_ < lines_.size() && !lines_[i_].blank && lines_[i_].indent > indent && key_colon(lines_[i_].text) == std::string::npos && !is_item(lines_[i_].text)) {
			text += " " + lines_[i_].text;
			++i_;
		}
		return scalar(text);
	}

	static bool balanced(const std::string& t) {
		int depth = 0;
		char quote = 0;
		for (size_t i = 0; i < t.size(); ++i) {
			const char c = t[i];
			if (quote) {
				if (quote == '"' && c == '\\') ++i;
				else if (c == quote) quote = 0;
			} else if (c == '"' || c == '\'') quote = c;
			else if (c == '[' || c == '{') ++depth;
			else if (c == ']' || c == '}') --depth;
		}
		return depth <= 0;
	}

	static void skip_spaces(const std::string& t, size_t& at) {
		while (at < t.size() && (t[at] == ' ' || t[at] == '\t')) ++at;
	}

	std::string quoted(const std::string& t, size_t& at, int number) {
		const char q = t[at++];
		std::string out;
		while (at < t.size()) {
			const char c = t[at++];
			if (q == '\'' && c == '\'') {
				if (at < t.size() && t[at] == '\'') {
					out += '\'';
					++at;
					continue;
				}
				return out;
			}
			if (q == '"' && c == '"') return out;
			if (q == '"' && c == '\\' && at < t.size()) {
				const char e = t[at++];
				switch (e) {
				case 'n': out += '\n'; break;
				case 't': out += '\t'; break;
				case 'r': out += '\r'; break;
				case '0': out += '\0'; break;
				case '"': out += '"'; break;
				case '\\': out += '\\'; break;
				case '/': out += '/'; break;
				case 'u':
					if (at + 4 <= t.size()) {
						const unsigned long cp = std::strtoul(t.substr(at, 4).c_str(), nullptr, 16);
						at += 4;
						if (cp < 0x80) out += static_cast<char>(cp);
						else if (cp < 0x800) {
							out += static_cast<char>(0xC0 | (cp >> 6));
							out += static_cast<char>(0x80 | (cp & 0x3F));
						} else {
							out += static_cast<char>(0xE0 | (cp >> 12));
							out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
							out += static_cast<char>(0x80 | (cp & 0x3F));
						}
					}
					break;
				default: out += '\\', out += e;
				}
				continue;
			}
			out += c;
		}
		fail(number, "a quoted string is not closed");
		return out;
	}

	Json flow(const std::string& t, size_t& at, int number) {
		skip_spaces(t, at);
		if (at >= t.size()) {
			fail(number, "a collection is not closed");
			return Json();
		}
		if (t[at] == '[') {
			++at;
			Json out = Json::array();
			skip_spaces(t, at);
			if (at < t.size() && t[at] == ']') {
				++at;
				return out;
			}
			while (!failed_) {
				out.push(flow_item(t, at, number, "]"));
				skip_spaces(t, at);
				if (at < t.size() && t[at] == ',') {
					++at;
					skip_spaces(t, at);
					if (at < t.size() && t[at] == ']') {
						++at;
						break;
					}
					continue;
				}
				if (at < t.size() && t[at] == ']') {
					++at;
					break;
				}
				fail(number, "expected ',' or ']' in a list");
			}
			return out;
		}
		if (t[at] == '{') {
			++at;
			Json out = Json::object();
			skip_spaces(t, at);
			if (at < t.size() && t[at] == '}') {
				++at;
				return out;
			}
			while (!failed_) {
				skip_spaces(t, at);
				std::string key;
				if (at < t.size() && (t[at] == '"' || t[at] == '\'')) key = quoted(t, at, number);
				else {
					const size_t start = at;
					while (at < t.size() && t[at] != ':' && t[at] != ',' && t[at] != '}') ++at;
					key = trim(std::string_view(t).substr(start, at - start));
				}
				skip_spaces(t, at);
				if (at >= t.size() || t[at] != ':') {
					fail(number, std::format("expected ':' after \"{}\" in a mapping", key));
					break;
				}
				++at;
				out.set(key, flow_item(t, at, number, "}"));
				skip_spaces(t, at);
				if (at < t.size() && t[at] == ',') {
					++at;
					skip_spaces(t, at);
					if (at < t.size() && t[at] == '}') {
						++at;
						break;
					}
					continue;
				}
				if (at < t.size() && t[at] == '}') {
					++at;
					break;
				}
				fail(number, "expected ',' or '}' in a mapping");
			}
			return out;
		}
		return flow_item(t, at, number, "]");
	}

	Json flow_item(const std::string& t, size_t& at, int number, const char* closer) {
		skip_spaces(t, at);
		if (at >= t.size()) {
			fail(number, "a collection is not closed");
			return Json();
		}
		if (t[at] == '[' || t[at] == '{') return flow(t, at, number);
		if (t[at] == '"' || t[at] == '\'') return Json(quoted(t, at, number));
		const size_t start = at;
		while (at < t.size() && t[at] != ',' && t[at] != closer[0] && t[at] != ']' && t[at] != '}') ++at;
		return scalar(trim(std::string_view(t).substr(start, at - start)));
	}

	Json block_scalar(const std::string& header, int number, int indent) {
		const bool literal = header[0] == '|';
		char chomp = 0;
		for (size_t k = 1; k < header.size(); ++k) {
			if (header[k] == '-' || header[k] == '+') chomp = header[k];
			else if (!std::isdigit(static_cast<unsigned char>(header[k])) && header[k] != ' ') {
				fail(number, "unexpected text after a block scalar's | or >");
				return Json();
			}
		}
		// its lines: blank ones, and those indented more than the key
		std::vector<std::string> body;
		int body_indent = -1;
		while (i_ < lines_.size()) {
			const Line& l = lines_[i_];
			if (trim(l.raw).empty()) {
				body.emplace_back();
				++i_;
				continue;
			}
			if (l.indent <= indent) break;
			if (body_indent < 0) body_indent = l.indent;
			if (l.indent < body_indent) break;
			body.push_back(l.raw.substr(static_cast<size_t>(body_indent)));
			++i_;
		}
		// trailing blank lines belong to no one (kept with +)
		size_t trailing = 0;
		while (!body.empty() && trim(body.back()).empty()) {
			body.pop_back();
			++trailing;
		}
		std::string out;
		for (size_t k = 0; k < body.size(); ++k) {
			std::string line = body[k];
			while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
			if (literal || k == 0) {
				if (k > 0) out += '\n';
				out += line;
			} else if (line.empty()) out += '\n';
			else if (!out.empty() && out.back() != '\n') out += ' ' + line;
			else out += line;
		}
		if (chomp != '-' && !body.empty()) out += '\n';
		if (chomp == '+') out += std::string(trailing, '\n');
		return Json(std::move(out));
	}
};

} // namespace

std::optional<Json> parse_yaml(std::string_view text, YamlError& error) {
	std::vector<Line> lines;
	int number = 0;
	size_t at = 0;
	if (text.starts_with("\xEF\xBB\xBF")) at = 3; // a BOM
	while (at <= text.size()) {
		const size_t nl = text.find('\n', at);
		std::string_view raw = text.substr(at, nl == std::string_view::npos ? std::string_view::npos : nl - at);
		at = nl == std::string_view::npos ? text.size() + 1 : nl + 1;
		++number;
		Line l;
		l.number = number;
		l.raw = std::string(raw);
		if (!l.raw.empty() && l.raw.back() == '\r') l.raw.pop_back();
		size_t indent = 0;
		while (indent < raw.size() && raw[indent] == ' ') ++indent;
		if (indent < raw.size() && raw[indent] == '\t') {
			error = { number, "tabs are not allowed for indentation (use spaces)" };
			return std::nullopt;
		}
		l.indent = static_cast<int>(indent);
		l.text = trim(strip_comment(raw.substr(indent)));
		l.blank = l.text.empty();
		lines.push_back(std::move(l));
	}
	error = {};
	Parser p(std::move(lines), error);
	return p.document();
}

} // namespace ed::flow
