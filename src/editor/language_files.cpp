#include "editor/language_files.hpp"

#include "core/files.hpp"

#include <Raven.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <format>
#include <map>
#include <memory>

namespace ed::langfiles {

// ---------------------------------------------------------------------------
//  TOML
// ---------------------------------------------------------------------------

namespace {

// Json has no mutable item access: the last item of an array we just pushed
Json& last_item(Json& array) { return const_cast<Json&>(array.items().back()); }

class TomlParser {
public:
	explicit TomlParser(std::string_view text) : s_(text) {}

	std::optional<Json> parse(std::string* error) {
		Json root = Json::object();
		Json* table = &root;
		while (ok_) {
			skip_blank_lines();
			if (at_end()) break;
			if (peek() == '[') {
				const bool array_table = peek(1) == '[';
				pos_ += array_table ? 2 : 1;
				skip_spaces();
				std::vector<std::string> path = parse_key();
				skip_spaces();
				if (!expect(']') || (array_table && !expect(']'))) break;
				if (!end_of_line()) break;
				table = &root;
				for (size_t i = 0; i < path.size() && ok_; ++i) {
					Json& next = table->member(path[i]);
					const bool last = i + 1 == path.size();
					if (last && array_table) {
						if (!next.is_array() && !next.is_null()) fail("'" + path[i] + "' is not an array of tables");
						next.push(Json::object());
						table = &last_item(next);
					} else if (next.is_array() && !next.items().empty() && next.items().back().is_object()) {
						table = &last_item(next); // [[a]] then [a.b]: the last a
					} else {
						if (next.is_null()) next = Json::object();
						if (!next.is_object()) fail("'" + path[i] + "' is not a table");
						table = &next;
					}
				}
				continue;
			}
			std::vector<std::string> path = parse_key();
			if (!ok_) break;
			skip_spaces();
			if (!expect('=')) break;
			skip_spaces();
			Json value = parse_value();
			if (!ok_) break;
			Json* target = table;
			for (size_t i = 0; i + 1 < path.size(); ++i) {
				Json& next = target->member(path[i]);
				if (next.is_null()) next = Json::object();
				if (!next.is_object()) {
					fail("'" + path[i] + "' is not a table");
					break;
				}
				target = &next;
			}
			if (!ok_) break;
			target->set(path.back(), std::move(value));
			end_of_line();
		}
		if (!ok_) {
			if (error) *error = error_;
			return std::nullopt;
		}
		return root;
	}

private:
	bool at_end() const { return pos_ >= s_.size(); }
	char peek(size_t ahead = 0) const { return pos_ + ahead < s_.size() ? s_[pos_ + ahead] : '\0'; }
	int line() const { return 1 + static_cast<int>(std::count(s_.begin(), s_.begin() + static_cast<long>(std::min(pos_, s_.size())), '\n')); }
	void fail(const std::string& why) {
		if (!ok_) return;
		ok_ = false;
		error_ = std::format("line {}: {}", line(), why);
	}
	bool expect(char c) {
		if (peek() != c) {
			fail(std::format("expected '{}'", c));
			return false;
		}
		++pos_;
		return true;
	}
	void skip_spaces() {
		while (!at_end() && (peek() == ' ' || peek() == '\t')) ++pos_;
	}
	void skip_comment() {
		if (peek() == '#')
			while (!at_end() && peek() != '\n') ++pos_;
	}
	void skip_blank_lines() {
		for (;;) {
			skip_spaces();
			skip_comment();
			if (peek() == '\r' || peek() == '\n') {
				++pos_;
				continue;
			}
			return;
		}
	}
	// spaces, newlines and comments (inside arrays)
	void skip_all() {
		for (;;) {
			skip_spaces();
			skip_comment();
			if (peek() == '\r' || peek() == '\n') ++pos_;
			else return;
		}
	}
	bool end_of_line() {
		skip_spaces();
		skip_comment();
		if (peek() == '\r') ++pos_;
		if (at_end() || peek() == '\n') {
			if (!at_end()) ++pos_;
			return true;
		}
		fail(std::format("unexpected '{}'", peek()));
		return false;
	}
	static bool bare(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-'; }
	std::vector<std::string> parse_key() {
		std::vector<std::string> path;
		for (;;) {
			skip_spaces();
			if (peek() == '"' || peek() == '\'') {
				Json k = parse_string();
				path.push_back(k.as_string());
			} else {
				const size_t start = pos_;
				while (!at_end() && bare(peek())) ++pos_;
				if (pos_ == start) {
					fail("expected a key");
					return path;
				}
				path.emplace_back(s_.substr(start, pos_ - start));
			}
			skip_spaces();
			if (peek() != '.') return path;
			++pos_;
		}
	}
	static void append_utf8(std::string& out, unsigned long cp) {
		if (cp < 0x80) out += static_cast<char>(cp);
		else if (cp < 0x800) {
			out += static_cast<char>(0xC0 | (cp >> 6));
			out += static_cast<char>(0x80 | (cp & 0x3F));
		} else if (cp < 0x10000) {
			out += static_cast<char>(0xE0 | (cp >> 12));
			out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
			out += static_cast<char>(0x80 | (cp & 0x3F));
		} else {
			out += static_cast<char>(0xF0 | (cp >> 18));
			out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
			out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
			out += static_cast<char>(0x80 | (cp & 0x3F));
		}
	}
	Json parse_string() {
		const char quote = peek();
		const bool multi = peek(1) == quote && peek(2) == quote;
		pos_ += multi ? 3 : 1;
		if (multi) { // a newline right after the opening marks is dropped
			if (peek() == '\r') ++pos_;
			if (peek() == '\n') ++pos_;
		}
		std::string out;
		for (;;) {
			if (at_end()) {
				fail("unterminated string");
				return {};
			}
			const char c = peek();
			if (c == quote && (!multi || (peek(1) == quote && peek(2) == quote))) {
				pos_ += multi ? 3 : 1;
				// """a"""" : up to two quotes more belong to the text
				if (multi)
					for (int extra = 0; extra < 2 && peek() == quote; ++extra, ++pos_) out += quote;
				return Json(out);
			}
			if (!multi && (c == '\n')) {
				fail("newline in a string");
				return {};
			}
			if (c == '\\' && quote == '"') {
				++pos_;
				const char e = peek();
				++pos_;
				switch (e) {
				case 'n': out += '\n'; break;
				case 't': out += '\t'; break;
				case 'r': out += '\r'; break;
				case 'b': out += '\b'; break;
				case 'f': out += '\f'; break;
				case '"': out += '"'; break;
				case '\\': out += '\\'; break;
				case 'u':
				case 'U': {
					const size_t n = e == 'u' ? 4 : 8;
					if (pos_ + n > s_.size()) {
						fail("bad unicode escape");
						return {};
					}
					const std::string hex(s_.substr(pos_, n));
					pos_ += n;
					append_utf8(out, std::strtoul(hex.c_str(), nullptr, 16));
					break;
				}
				case '\r':
				case '\n':
					if (multi) { // a line-ending backslash: the newline and the spaces after it go
						while (!at_end() && (peek() == ' ' || peek() == '\t' || peek() == '\n' || peek() == '\r')) ++pos_;
						break;
					}
					[[fallthrough]];
				default: fail("bad escape"); return {};
				}
				continue;
			}
			out += c;
			++pos_;
		}
	}
	Json parse_value() {
		const char c = peek();
		if (c == '"' || c == '\'') return parse_string();
		if (c == '[') {
			++pos_;
			Json array = Json::array();
			for (;;) {
				skip_all();
				if (peek() == ']') {
					++pos_;
					return array;
				}
				array.push(parse_value());
				if (!ok_) return {};
				skip_all();
				if (peek() == ',') {
					++pos_;
					continue;
				}
				if (peek() == ']') {
					++pos_;
					return array;
				}
				fail("expected ',' or ']'");
				return {};
			}
		}
		if (c == '{') {
			++pos_;
			Json table = Json::object();
			skip_spaces();
			if (peek() == '}') {
				++pos_;
				return table;
			}
			for (;;) {
				std::vector<std::string> path = parse_key();
				if (!ok_) return {};
				skip_spaces();
				if (!expect('=')) return {};
				skip_spaces();
				Json value = parse_value();
				if (!ok_) return {};
				Json* target = &table;
				for (size_t i = 0; i + 1 < path.size(); ++i) {
					Json& next = target->member(path[i]);
					if (next.is_null()) next = Json::object();
					target = &next;
				}
				target->set(path.back(), std::move(value));
				skip_spaces();
				if (peek() == ',') {
					++pos_;
					skip_spaces();
					continue;
				}
				if (!expect('}')) return {};
				return table;
			}
		}
		// a bare word: true, false, a number, a date
		const size_t start = pos_;
		while (!at_end() && !std::isspace(static_cast<unsigned char>(peek())) && peek() != ',' && peek() != ']' && peek() != '}' && peek() != '#') ++pos_;
		const std::string word(s_.substr(start, pos_ - start));
		if (word.empty()) {
			fail("expected a value");
			return {};
		}
		if (word == "true") return Json(true);
		if (word == "false") return Json(false);
		std::string digits;
		for (char d : word)
			if (d != '_') digits += d;
		if (digits == "inf" || digits == "+inf" || digits == "-inf" || digits == "nan" || digits == "+nan" || digits == "-nan") return Json(digits);
		char* end = nullptr;
		if (digits.starts_with("0x") || digits.starts_with("0o") || digits.starts_with("0b")) {
			const int base = digits[1] == 'x' ? 16 : digits[1] == 'o' ? 8 : 2;
			const long long v = std::strtoll(digits.c_str() + 2, &end, base);
			if (end && *end == '\0') return Json(v);
		} else {
			const double v = std::strtod(digits.c_str(), &end);
			if (end && *end == '\0' && !digits.empty() && (std::isdigit(static_cast<unsigned char>(digits[0])) || digits[0] == '-' || digits[0] == '+'))
				return Json(v);
		}
		// dates and times: kept as written
		if (!word.empty() && std::isdigit(static_cast<unsigned char>(word[0]))) {
			std::string date = word;
			// "1979-05-27 07:32:00": a space between the date and the time
			if (word.size() == 10 && peek() == ' ' && std::isdigit(static_cast<unsigned char>(peek(1)))) {
				++pos_;
				const size_t t = pos_;
				while (!at_end() && !std::isspace(static_cast<unsigned char>(peek())) && peek() != ',' && peek() != ']' && peek() != '}') ++pos_;
				date += " " + std::string(s_.substr(t, pos_ - t));
			}
			return Json(date);
		}
		fail("bad value '" + word + "'");
		return {};
	}

	std::string_view s_;
	size_t pos_ = 0;
	bool ok_ = true;
	std::string error_;
};

} // namespace

std::optional<Json> parse_toml(std::string_view text, std::string* error) {
	if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);
	return TomlParser(text).parse(error);
}

std::string strip_jsonc(std::string_view text) {
	std::string out;
	out.reserve(text.size());
	for (size_t i = 0; i < text.size(); ++i) {
		const char c = text[i];
		if (c == '"') { // a string, escapes kept
			const size_t start = i++;
			while (i < text.size() && text[i] != '"') i += text[i] == '\\' ? 2 : 1;
			out.append(text.substr(start, std::min(i, text.size() - 1) - start + 1));
			continue;
		}
		if (c == '/' && i + 1 < text.size() && text[i + 1] == '/') {
			while (i < text.size() && text[i] != '\n') ++i;
			out += '\n';
			continue;
		}
		if (c == '/' && i + 1 < text.size() && text[i + 1] == '*') {
			const size_t end = text.find("*/", i + 2);
			i = end == std::string_view::npos ? text.size() : end + 1;
			out += ' ';
			continue;
		}
		out += c;
	}
	// trailing commas: ",  ]" / ", }"
	std::string clean;
	clean.reserve(out.size());
	for (size_t i = 0; i < out.size(); ++i) {
		const char c = out[i];
		if (c == '"') {
			const size_t start = i++;
			while (i < out.size() && out[i] != '"') i += out[i] == '\\' ? 2 : 1;
			clean.append(out, start, std::min(i, out.size() - 1) - start + 1);
			continue;
		}
		if (c == ',') {
			size_t j = i + 1;
			while (j < out.size() && std::isspace(static_cast<unsigned char>(out[j]))) ++j;
			if (j < out.size() && (out[j] == ']' || out[j] == '}')) continue;
		}
		clean += c;
	}
	return clean;
}

// ---------------------------------------------------------------------------
//  Grammar
// ---------------------------------------------------------------------------

namespace {

std::string lower(std::string_view s) {
	std::string out(s);
	for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	return out;
}

bool iequal(std::string_view a, std::string_view b) {
	return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
		return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
	});
}

// ["a", "b"] or "a b" (words)
std::vector<std::string> words(const Json& value) {
	std::vector<std::string> out;
	auto add_words = [&](std::string_view text) {
		size_t i = 0;
		while (i < text.size()) {
			while (i < text.size() && std::isspace(static_cast<unsigned char>(text[i]))) ++i;
			const size_t start = i;
			while (i < text.size() && !std::isspace(static_cast<unsigned char>(text[i]))) ++i;
			if (i > start) out.emplace_back(text.substr(start, i - start));
		}
	};
	if (value.is_string()) add_words(value.as_string());
	else
		for (const Json& item : value.items())
			if (item.is_string() && !item.as_string().empty()) out.push_back(item.as_string());
	return out;
}

// strings as they are (quotes, markers: a space is no separator here)
std::vector<std::string> strings(const Json& value) {
	std::vector<std::string> out;
	if (value.is_string()) {
		if (!value.as_string().empty()) out.push_back(value.as_string());
	} else
		for (const Json& item : value.items())
			if (item.is_string() && !item.as_string().empty()) out.push_back(item.as_string());
	return out;
}

std::string extension(std::string e) {
	while (!e.empty() && e.front() == '.') e.erase(e.begin());
	return e;
}

void add_unique(std::vector<std::string>& to, const std::string& value) {
	if (!value.empty() && std::find(to.begin(), to.end(), value) == to.end()) to.push_back(value);
}

std::vector<std::pair<std::string, std::string>> pairs(const Json& value) {
	std::vector<std::pair<std::string, std::string>> out;
	for (const Json& item : value.items()) {
		if (item.is_array() && item.size() == 2 && item[0].is_string() && item[1].is_string()) out.emplace_back(item[0].as_string(), item[1].as_string());
		else if (item.is_object() && item["open"].is_string() && item["close"].is_string()) out.emplace_back(item["open"].as_string(), item["close"].as_string());
	}
	return out;
}

} // namespace

std::optional<Grammar> grammar_from_json(const Json& t, std::string& error) {
	Grammar g;
	g.name = t["name"].as_string();
	if (g.name.empty()) {
		error = "a grammar needs a name";
		return std::nullopt;
	}
	if (g.name.find_first_of(";,") != std::string::npos) {
		error = "a language's name cannot hold ';' or ','";
		return std::nullopt;
	}
	g.id = t["id"].is_string() && !t["id"].as_string().empty() ? t["id"].as_string() : lower(g.name);
	for (const std::string& e : strings(t["extensions"])) add_unique(g.extensions, extension(e));
	for (const std::string& f : strings(t["filenames"])) add_unique(g.filenames, f);
	g.keywords = words(t["keywords"]);
	g.types = words(t["types"]);
	g.constants = words(t["constants"]);
	g.ignore_case = t["ignore_case"].as_bool();
	g.nested_comments = t["nested_comments"].as_bool();
	g.char_literals = t["char_literals"].as_bool();
	g.directive = t["directive"].as_string();
	g.annotation = t["annotation"].as_string();
	const Json& comments = t["comments"];
	g.line_comment = comments["line"].as_string();
	if (comments["block"].is_array() && comments["block"].size() == 2) {
		g.block_comment_start = comments["block"][0].as_string();
		g.block_comment_end = comments["block"][1].as_string();
	}
	const Json& str = t["strings"];
	for (const std::string& q : strings(str["quotes"])) {
		if (q.size() != 1) {
			error = "strings.quotes are single characters (\"" + q + "\")";
			return std::nullopt;
		}
		add_unique(g.string_quotes, q);
	}
	for (const std::string& m : strings(str["multiline"])) add_unique(g.multiline_strings, m);
	g.brackets = pairs(t["brackets"]);
	return g;
}

std::optional<Grammar> parse_grammar(std::string_view toml, std::string& error) {
	std::optional<Json> t = parse_toml(toml, &error);
	if (!t) return std::nullopt;
	return grammar_from_json(*t, error);
}

bool apply_vscode_configuration(Grammar& g, std::string_view json, std::string& error) {
	std::optional<Json> c = Json::parse(strip_jsonc(json));
	if (!c || !c->is_object()) {
		error = "language-configuration.json is not JSON";
		return false;
	}
	const Json& comments = (*c)["comments"];
	if (g.line_comment.empty()) g.line_comment = comments["lineComment"].as_string();
	if (g.block_comment_start.empty() && comments["blockComment"].is_array() && comments["blockComment"].size() == 2) {
		g.block_comment_start = comments["blockComment"][0].as_string();
		g.block_comment_end = comments["blockComment"][1].as_string();
	}
	if (g.brackets.empty()) g.brackets = pairs((*c)["brackets"]);
	if (g.string_quotes.empty()) {
		// autoClosingPairs [{ "open": "\"", "close": "\"", "notIn": ["string"] }] or [["'", "'"]]
		for (const auto& [open, close] : pairs((*c)["autoClosingPairs"]))
			if (open == close && open.size() == 1 && (open == "\"" || open == "'" || open == "`")) add_unique(g.string_quotes, open);
	}
	return true;
}

// ---------------------------------------------------------------------------
//  Registry
// ---------------------------------------------------------------------------

namespace {

std::string join(const std::vector<std::string>& items, char sep) {
	std::string out;
	for (const std::string& i : items) {
		if (!out.empty()) out += sep;
		out += i;
	}
	return out;
}

// what Rlanguage_register gets (owns the strings the descriptor points to)
struct Desc {
	std::string name, extensions, keywords, types, constants, line, block_start, block_end, quotes, multiline, directive, annotation,
		script;
	Ruint flags = 0;
	bool has_script = false;

	static Desc from(const Grammar& g) {
		Desc d;
		d.name = g.name;
		d.extensions = join(g.extensions, ';');
		d.keywords = join(g.keywords, ' ');
		d.types = join(g.types, ' ');
		d.constants = join(g.constants, ' ');
		d.line = g.line_comment;
		d.block_start = g.block_comment_start;
		d.block_end = g.block_comment_end;
		for (const std::string& q : g.string_quotes) d.quotes += q;
		d.multiline = join(g.multiline_strings, ' ');
		d.directive = g.directive;
		d.annotation = g.annotation;
		if (g.ignore_case) d.flags |= R_LANGUAGE_IGNORE_CASE;
		if (g.nested_comments) d.flags |= R_LANGUAGE_NESTED_COMMENTS;
		if (g.char_literals) d.flags |= R_LANGUAGE_CHAR_LITERALS;
		return d;
	}
	static Desc snapshot(const RLanguageDesc& r) {
		auto s = [](const char* p) { return p ? std::string(p) : std::string(); };
		Desc d;
		d.name = s(r.name);
		d.extensions = s(r.extensions);
		d.keywords = s(r.keywords);
		d.types = s(r.types);
		d.constants = s(r.constants);
		d.line = s(r.line_comment);
		d.block_start = s(r.block_comment_start);
		d.block_end = s(r.block_comment_end);
		d.quotes = s(r.string_quotes);
		d.multiline = s(r.multiline_strings);
		d.directive = s(r.directive);
		d.annotation = s(r.annotation);
		d.flags = r.flags;
		d.has_script = r.script_language != nullptr;
		d.script = s(r.script_language);
		return d;
	}
	// nothing maps to it any more, nothing is colored
	static Desc empty(const std::string& name) {
		Desc d;
		d.name = name;
		return d;
	}
	bool apply() const {
		auto p = [](const std::string& v) { return v.empty() ? nullptr : v.c_str(); };
		RLanguageDesc r{};
		r.name = name.c_str();
		r.extensions = p(extensions);
		r.keywords = p(keywords);
		r.types = p(types);
		r.constants = p(constants);
		r.line_comment = p(line);
		r.block_comment_start = p(block_start);
		r.block_comment_end = p(block_end);
		r.string_quotes = p(quotes);
		r.multiline_strings = p(multiline);
		r.directive = p(directive);
		r.annotation = p(annotation);
		r.flags = flags;
		r.script_language = has_script ? script.c_str() : nullptr;
		return Rlanguage_register(&r) != 0;
	}
};

struct Entry {
	std::string owner;
	std::unique_ptr<Grammar> grammar; // stable address: find() hands it out
};

struct Slot {
	std::string name;         // as first written
	std::optional<Desc> base; // what was there before the first file grammar (a built-in, languages.cpp)
	std::vector<Entry> stack; // the last one is active
};

std::map<std::string, Slot>& slots() { // by lower-case name
	static std::map<std::string, Slot> s;
	return s;
}

// the top of the stack, else what was there before, else the name emptied (Raven cannot remove one)
void activate(Slot& slot, const std::string& name) {
	if (!slot.stack.empty()) Desc::from(*slot.stack.back().grammar).apply();
	else if (slot.base) slot.base->apply();
	else Desc::empty(name).apply();
}

} // namespace

bool register_grammar(const std::string& owner, Grammar grammar, std::string& error) {
	if (grammar.name.empty()) {
		error = "a grammar needs a name";
		return false;
	}
	if (grammar.id.empty()) grammar.id = lower(grammar.name);
	const std::string key = lower(grammar.name);
	auto [it, fresh] = slots().try_emplace(key);
	Slot& slot = it->second;
	if (fresh) slot.name = grammar.name;
	if (fresh) {
		RLanguageDesc existing{};
		if (Rlanguage_get(grammar.name.c_str(), &existing) && existing.name && iequal(existing.name, grammar.name)) slot.base = Desc::snapshot(existing);
	}
	auto mine = std::find_if(slot.stack.begin(), slot.stack.end(), [&](const Entry& e) { return e.owner == owner; });
	if (mine != slot.stack.end()) slot.stack.erase(mine);
	slot.stack.push_back({ owner, std::make_unique<Grammar>(std::move(grammar)) });
	if (!Desc::from(*slot.stack.back().grammar).apply()) {
		error = "Rlanguage_register refused " + slot.stack.back().grammar->name;
		slot.stack.pop_back();
		activate(slot, slot.base ? slot.base->name : slot.name);
		return false;
	}
	return true;
}

int register_plugin_languages(const std::string& owner, const fs::path& plugin_dir, const Json& languages, std::vector<std::string>& errors) {
	int count = 0;
	for (const Json& entry : languages.items()) {
		const std::string id = entry["id"].as_string();
		const std::string label = id.empty() ? std::string("a language") : id;
		std::optional<Grammar> g;
		std::string error;
		auto inside = [&](const std::string& relative, fs::path& out) {
			const fs::path p = fs::path(relative).lexically_normal();
			if (p.is_absolute() || (!p.empty() && *p.begin() == "..")) {
				errors.push_back(label + ": " + relative + " is outside the plugin");
				return false;
			}
			out = plugin_dir / p;
			return true;
		};
		if (entry["grammar"].is_string()) {
			fs::path path;
			if (!inside(entry["grammar"].as_string(), path)) continue;
			std::string text;
			if (!files::read(path, text)) {
				errors.push_back(label + ": cannot read " + entry["grammar"].as_string());
				continue;
			}
			g = parse_grammar(text, error);
		} else {
			// no grammar file: the manifest entry itself (a name, extensions; colors from a configuration)
			Json t = entry;
			if (!t["name"].is_string()) t.set("name", id);
			g = grammar_from_json(t, error);
		}
		if (!g) {
			errors.push_back(label + ": " + error);
			continue;
		}
		if (!id.empty()) g->id = id;
		for (const std::string& e : strings(entry["extensions"])) add_unique(g->extensions, extension(e));
		for (const std::string& f : strings(entry["filenames"])) add_unique(g->filenames, f);
		if (entry["configuration"].is_string()) {
			fs::path path;
			std::string text;
			if (inside(entry["configuration"].as_string(), path)) {
				if (!files::read(path, text)) errors.push_back(label + ": cannot read " + entry["configuration"].as_string());
				else if (!apply_vscode_configuration(*g, text, error)) errors.push_back(label + ": " + error);
			}
		}
		if (register_grammar(owner, std::move(*g), error)) ++count;
		else errors.push_back(label + ": " + error);
	}
	return count;
}

void unregister_owner(const std::string& owner) {
	for (auto& [key, slot] : slots()) {
		const bool was_active = !slot.stack.empty() && slot.stack.back().owner == owner;
		const size_t before = slot.stack.size();
		std::erase_if(slot.stack, [&](const Entry& e) { return e.owner == owner; });
		if (was_active || (before != slot.stack.size() && slot.stack.empty())) activate(slot, slot.base ? slot.base->name : slot.name);
	}
}

std::vector<std::string> registered(const std::string& owner) {
	std::vector<std::string> out;
	for (const auto& [key, slot] : slots())
		for (const Entry& e : slot.stack)
			if (owner.empty() || e.owner == owner) out.push_back(e.grammar->name);
	return out;
}

const Grammar* find(std::string_view name_or_id) {
	for (const auto& [key, slot] : slots()) {
		if (slot.stack.empty()) continue;
		const Grammar* g = slot.stack.back().grammar.get();
		if (iequal(g->name, name_or_id) || iequal(g->id, name_or_id)) return g;
	}
	return nullptr;
}

std::vector<std::pair<std::string, std::string>> brackets_for(std::string_view language) {
	if (const Grammar* g = find(language); g && !g->brackets.empty()) return g->brackets;
	return { { "{", "}" }, { "[", "]" }, { "(", ")" } };
}

const char* language_for_path(const fs::path& path) {
	const std::string name = path.filename().string();
	if (!name.empty()) {
		for (const auto& [key, slot] : slots()) {
			if (slot.stack.empty()) continue;
			const Grammar* g = slot.stack.back().grammar.get();
			for (const std::string& f : g->filenames)
				if (f == name) return g->name.c_str();
		}
	}
	return Rlanguage_for_file(files::generic(path).c_str());
}

} // namespace ed::langfiles
