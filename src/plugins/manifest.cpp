#include "plugins/manifest.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <format>
#include <system_error>

namespace ed::plugins {

// ===========================================================================
//  TOML
// ===========================================================================

namespace {

struct Node {
	enum class Kind { Null, Bool, Number, String, Array, Table };
	Kind kind = Kind::Null;
	bool boolean = false;
	double number = 0.0;
	std::string text;
	std::vector<Node> items;                        // Array
	std::vector<std::pair<std::string, Node>> keys; // Table
	bool tables_array = false; // an array made by [[headers]]
	bool frozen = false;       // an inline table / a value: no header may add to it
	bool header = false;       // a table named by its own [header] (a second one is an error)

	Node* find(std::string_view key) {
		for (auto& [k, v] : keys)
			if (k == key) return &v;
		return nullptr;
	}
	Node& add(std::string key) {
		keys.emplace_back(std::move(key), Node{});
		return keys.back().second;
	}
	Json json() const {
		switch (kind) {
		case Kind::Null: return Json();
		case Kind::Bool: return Json(boolean);
		case Kind::Number: return Json(number);
		case Kind::String: return Json(text);
		case Kind::Array: {
			Json out = Json::array();
			for (const Node& n : items) out.push(n.json());
			return out;
		}
		case Kind::Table: {
			Json out = Json::object();
			for (const auto& [k, v] : keys) out.set(k, v.json());
			return out;
		}
		}
		return Json();
	}
};

Node make_table() {
	Node n;
	n.kind = Node::Kind::Table;
	return n;
}

class TomlReader {
public:
	explicit TomlReader(std::string_view text) : s_(text) {}

	std::optional<Json> read(std::string* error) {
		root_ = make_table();
		if (!document()) {
			if (error) *error = std::format("line {}: {}", line_, error_);
			return std::nullopt;
		}
		return root_.json();
	}

private:
	std::string_view s_;
	size_t i_ = 0;
	int line_ = 1;
	std::string error_;
	Node root_;
	std::vector<std::string> table_; // the [header] keys are set under

	bool fail(std::string message) {
		if (error_.empty()) error_ = std::move(message);
		return false;
	}
	bool at_end() const { return i_ >= s_.size(); }
	char peek(size_t ahead = 0) const { return i_ + ahead < s_.size() ? s_[i_ + ahead] : '\0'; }
	void skip_spaces() {
		while (!at_end() && (s_[i_] == ' ' || s_[i_] == '\t')) ++i_;
	}
	void skip_comment() {
		if (peek() == '#')
			while (!at_end() && s_[i_] != '\n') ++i_;
	}
	bool newline() {
		if (peek() == '\r' && peek(1) == '\n') {
			i_ += 2;
			++line_;
			return true;
		}
		if (peek() == '\n') {
			++i_;
			++line_;
			return true;
		}
		return false;
	}
	// spaces, comments and line breaks (inside arrays)
	void skip_blank() {
		for (;;) {
			skip_spaces();
			skip_comment();
			if (!newline()) return;
		}
	}
	bool end_of_line() {
		skip_spaces();
		skip_comment();
		if (at_end() || newline()) return true;
		return fail(std::format("unexpected '{}' after a value", peek()));
	}

	bool document() {
		while (true) {
			skip_blank();
			if (at_end()) return true;
			if (peek() == '[') {
				if (!header()) return false;
			} else {
				if (!key_value(table_node())) return false;
				if (!end_of_line()) return false;
			}
		}
	}

	// the table a [header] names now (an array of tables: its last one)
	Node* table_node() {
		Node* cur = &root_;
		for (const std::string& k : table_) {
			Node* next = cur->find(k);
			if (!next) return nullptr;
			cur = next->kind == Node::Kind::Array ? &next->items.back() : next;
		}
		return cur;
	}

	static bool bare_char(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-'; }

	bool key_part(std::string& out) {
		skip_spaces();
		const char c = peek();
		if (c == '"') {
			if (peek(1) == '"' && peek(2) == '"') return fail("a key cannot be a multi-line string");
			return basic_string(out);
		}
		if (c == '\'') return literal_string(out);
		const size_t start = i_;
		while (!at_end() && bare_char(s_[i_])) ++i_;
		if (i_ == start) return fail(c == '\0' ? "a key is missing" : std::format("unexpected '{}' where a key goes", c));
		out = std::string(s_.substr(start, i_ - start));
		return true;
	}
	bool key_path(std::vector<std::string>& out) {
		for (;;) {
			std::string part;
			if (!key_part(part)) return false;
			out.push_back(std::move(part));
			skip_spaces();
			if (peek() != '.') return true;
			++i_;
		}
	}

	bool header() {
		const bool array = peek(1) == '[';
		i_ += array ? 2 : 1;
		std::vector<std::string> path;
		if (!key_path(path)) return false;
		skip_spaces();
		if (peek() != ']' || (array && peek(1) != ']')) return fail(array ? "']]' expected" : "']' expected");
		i_ += array ? 2 : 1;
		if (!end_of_line()) return false;
		Node* cur = &root_;
		for (size_t k = 0; k < path.size(); ++k) {
			const bool last = k + 1 == path.size();
			Node* next = cur->find(path[k]);
			if (last && array) {
				if (!next) {
					next = &cur->add(path[k]);
					next->kind = Node::Kind::Array;
					next->tables_array = true;
				} else if (next->kind != Node::Kind::Array || !next->tables_array) {
					return fail(std::format("'{}' is not an array of tables", path[k]));
				}
				next->items.push_back(make_table());
				next->items.back().header = true;
				break;
			}
			if (!next) {
				next = &cur->add(path[k]);
				*next = make_table();
			} else if (next->kind == Node::Kind::Array && next->tables_array) {
				next = &next->items.back();
			} else if (next->kind != Node::Kind::Table || next->frozen) {
				return fail(std::format("'{}' is already a value", path[k]));
			}
			if (last) {
				if (next->header) return fail(std::format("the table [{}] is defined twice", path[k]));
				next->header = true;
			}
			cur = next;
		}
		table_ = std::move(path);
		return true;
	}

	bool key_value(Node* table) {
		if (!table) return fail("no table to put the key in");
		std::vector<std::string> path;
		if (!key_path(path)) return false;
		skip_spaces();
		if (peek() != '=') return fail("'=' expected after a key");
		++i_;
		skip_spaces();
		Node value;
		if (!read_value(value)) return false;
		Node* cur = table;
		for (size_t k = 0; k + 1 < path.size(); ++k) {
			Node* next = cur->find(path[k]);
			if (!next) {
				next = &cur->add(path[k]);
				*next = make_table();
			} else if (next->kind != Node::Kind::Table || next->frozen) {
				return fail(std::format("'{}' is already a value", path[k]));
			}
			cur = next;
		}
		if (cur->find(path.back())) return fail(std::format("the key '{}' is set twice", path.back()));
		value.frozen = true;
		cur->add(path.back()) = std::move(value);
		return true;
	}

	bool read_value(Node& out) {
		const char c = peek();
		if (c == '"') {
			out.kind = Node::Kind::String;
			if (peek(1) == '"' && peek(2) == '"') return multiline_basic(out.text);
			return basic_string(out.text);
		}
		if (c == '\'') {
			out.kind = Node::Kind::String;
			if (peek(1) == '\'' && peek(2) == '\'') return multiline_literal(out.text);
			return literal_string(out.text);
		}
		if (c == '[') return array(out);
		if (c == '{') return inline_table(out);
		if (s_.substr(i_).starts_with("true") && !bare_char(peek(4))) {
			i_ += 4;
			out.kind = Node::Kind::Bool;
			out.boolean = true;
			return true;
		}
		if (s_.substr(i_).starts_with("false") && !bare_char(peek(5))) {
			i_ += 5;
			out.kind = Node::Kind::Bool;
			out.boolean = false;
			return true;
		}
		return number_or_date(out);
	}

	bool number_or_date(Node& out) {
		const size_t start = i_;
		while (!at_end()) {
			const char c = s_[i_];
			if (std::isalnum(static_cast<unsigned char>(c)) || c == '+' || c == '-' || c == '.' || c == '_' || c == ':') ++i_;
			else if (c == ' ' && i_ - start == 10 && std::isdigit(static_cast<unsigned char>(peek(1)))) ++i_; // "1979-05-27 07:32:00"
			else break;
		}
		std::string raw(s_.substr(start, i_ - start));
		if (raw.empty()) return fail(at_end() ? "a value is missing" : std::format("unexpected '{}' where a value goes", peek()));
		// a date / time: kept as written
		if ((raw.size() >= 10 && raw[4] == '-' && std::isdigit(static_cast<unsigned char>(raw[0]))) || (raw.size() >= 8 && raw[2] == ':')) {
			out.kind = Node::Kind::String;
			out.text = raw;
			return true;
		}
		std::string digits;
		for (char ch : raw)
			if (ch != '_') digits += ch;
		out.kind = Node::Kind::Number;
		const std::string_view d(digits);
		const bool negative = d.starts_with('-');
		const std::string_view body = d.starts_with('-') || d.starts_with('+') ? d.substr(1) : d;
		if (body == "inf") {
			out.number = negative ? -HUGE_VAL : HUGE_VAL;
			return true;
		}
		if (body == "nan") {
			out.number = 0.0; // JSON has no NaN
			return true;
		}
		int base = 10;
		if (body.starts_with("0x")) base = 16;
		else if (body.starts_with("0o")) base = 8;
		else if (body.starts_with("0b")) base = 2;
		char* end = nullptr;
		if (base != 10) {
			const std::string b(body.substr(2));
			const long long v = std::strtoll(b.c_str(), &end, base);
			if (b.empty() || *end) return fail(std::format("'{}' is not a number", raw));
			out.number = static_cast<double>(negative ? -v : v);
			return true;
		}
		const double v = std::strtod(digits.c_str(), &end);
		if (digits.empty() || *end) return fail(std::format("'{}' is not a value (a string needs quotes)", raw));
		out.number = v;
		return true;
	}

	bool unicode_escape(std::string& out, int digits) {
		unsigned long cp = 0;
		for (int k = 0; k < digits; ++k) {
			const char h = peek();
			if (!std::isxdigit(static_cast<unsigned char>(h))) return fail("a broken \\u escape");
			cp = cp * 16 + static_cast<unsigned long>(std::isdigit(static_cast<unsigned char>(h)) ? h - '0' : (std::tolower(static_cast<unsigned char>(h)) - 'a' + 10));
			++i_;
		}
		if (cp < 0x80) out += static_cast<char>(cp);
		else if (cp < 0x800) {
			out += static_cast<char>(0xC0 | (cp >> 6));
			out += static_cast<char>(0x80 | (cp & 0x3F));
		} else if (cp < 0x10000) {
			out += static_cast<char>(0xE0 | (cp >> 12));
			out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
			out += static_cast<char>(0x80 | (cp & 0x3F));
		} else if (cp < 0x110000) {
			out += static_cast<char>(0xF0 | (cp >> 18));
			out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
			out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
			out += static_cast<char>(0x80 | (cp & 0x3F));
		} else {
			return fail("a \\U escape out of Unicode");
		}
		return true;
	}

	bool escape(std::string& out) {
		++i_; // the backslash
		const char c = peek();
		++i_;
		switch (c) {
		case 'b': out += '\b'; return true;
		case 't': out += '\t'; return true;
		case 'n': out += '\n'; return true;
		case 'f': out += '\f'; return true;
		case 'r': out += '\r'; return true;
		case 'e': out += '\x1B'; return true;
		case '"': out += '"'; return true;
		case '\\': out += '\\'; return true;
		case 'u': return unicode_escape(out, 4);
		case 'U': return unicode_escape(out, 8);
		default: return fail(std::format("an unknown escape '\\{}'", c));
		}
	}

	bool basic_string(std::string& out) {
		++i_;
		while (!at_end()) {
			const char c = s_[i_];
			if (c == '"') {
				++i_;
				return true;
			}
			if (c == '\n') return fail("a string ends at the end of its line");
			if (c == '\\') {
				if (!escape(out)) return false;
				continue;
			}
			out += c;
			++i_;
		}
		return fail("a string is not closed");
	}
	bool literal_string(std::string& out) {
		++i_;
		while (!at_end()) {
			const char c = s_[i_];
			if (c == '\'') {
				++i_;
				return true;
			}
			if (c == '\n') return fail("a string ends at the end of its line");
			out += c;
			++i_;
		}
		return fail("a string is not closed");
	}
	bool multiline_basic(std::string& out) {
		i_ += 3;
		newline(); // a line break right after the opening is dropped
		while (!at_end()) {
			if (s_.substr(i_).starts_with("\"\"\"")) {
				i_ += 3;
				// up to two quotes right before the closing ones belong to the string
				for (int extra = 0; extra < 2 && peek() == '"'; ++extra) {
					out += '"';
					++i_;
				}
				return true;
			}
			const char c = s_[i_];
			if (c == '\\') {
				// a backslash at the end of a line: the break and the blanks after it go
				size_t j = i_ + 1;
				while (j < s_.size() && (s_[j] == ' ' || s_[j] == '\t')) ++j;
				if (j < s_.size() && (s_[j] == '\n' || s_[j] == '\r')) {
					i_ = j;
					while (!at_end() && (s_[i_] == ' ' || s_[i_] == '\t' || s_[i_] == '\n' || s_[i_] == '\r')) {
						if (s_[i_] == '\n') ++line_;
						++i_;
					}
					continue;
				}
				if (!escape(out)) return false;
				continue;
			}
			if (c == '\n') ++line_;
			out += c;
			++i_;
		}
		return fail("a multi-line string is not closed");
	}
	bool multiline_literal(std::string& out) {
		i_ += 3;
		newline();
		while (!at_end()) {
			if (s_.substr(i_).starts_with("'''")) {
				i_ += 3;
				for (int extra = 0; extra < 2 && peek() == '\''; ++extra) {
					out += '\'';
					++i_;
				}
				return true;
			}
			if (s_[i_] == '\n') ++line_;
			out += s_[i_++];
		}
		return fail("a multi-line string is not closed");
	}

	bool array(Node& out) {
		++i_;
		out.kind = Node::Kind::Array;
		for (;;) {
			skip_blank();
			if (peek() == ']') {
				++i_;
				return true;
			}
			Node item;
			if (!read_value(item)) return false;
			item.frozen = true;
			out.items.push_back(std::move(item));
			skip_blank();
			if (peek() == ',') {
				++i_;
				continue;
			}
			if (peek() == ']') {
				++i_;
				return true;
			}
			return fail("',' or ']' expected in an array");
		}
	}

	bool inline_table(Node& out) {
		++i_;
		out = make_table();
		skip_blank(); // (TOML 1.1 allows line breaks in inline tables; read them leniently)
		if (peek() == '}') {
			++i_;
			out.frozen = true;
			return true;
		}
		for (;;) {
			skip_blank();
			if (!key_value(&out)) return false;
			skip_blank();
			if (peek() == ',') {
				++i_;
				skip_blank();
				if (peek() == '}') { // a trailing comma (TOML 1.1)
					++i_;
					break;
				}
				continue;
			}
			if (peek() == '}') {
				++i_;
				break;
			}
			return fail("',' or '}' expected in an inline table");
		}
		out.frozen = true;
		return true;
	}
};

} // namespace

std::optional<Json> parse_toml(std::string_view text, std::string* error) {
	if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3); // a BOM
	return TomlReader(text).read(error);
}

// ===========================================================================
//  versions
// ===========================================================================

std::optional<Version> parse_version(std::string_view text) {
	if (text.starts_with('v')) text.remove_prefix(1);
	Version v;
	const size_t plus = text.find('+'); // build metadata: ignored
	if (plus != std::string_view::npos) text = text.substr(0, plus);
	const size_t dash = text.find('-');
	if (dash != std::string_view::npos) {
		v.pre = std::string(text.substr(dash + 1));
		if (v.pre.empty()) return std::nullopt;
		text = text.substr(0, dash);
	}
	int* parts[] = { &v.major, &v.minor, &v.patch };
	int n = 0;
	while (!text.empty()) {
		if (n == 3) return std::nullopt;
		const size_t dot = text.find('.');
		const std::string_view part = text.substr(0, dot);
		if (part.empty() || part.size() > 9 || !std::all_of(part.begin(), part.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)); })) return std::nullopt;
		*parts[n++] = std::atoi(std::string(part).c_str());
		if (dot == std::string_view::npos) break;
		text = text.substr(dot + 1);
		if (text.empty()) return std::nullopt;
	}
	if (n != 3) return std::nullopt;
	return v;
}

int compare(const Version& a, const Version& b) {
	if (a.major != b.major) return a.major < b.major ? -1 : 1;
	if (a.minor != b.minor) return a.minor < b.minor ? -1 : 1;
	if (a.patch != b.patch) return a.patch < b.patch ? -1 : 1;
	if (a.pre == b.pre) return 0;
	if (a.pre.empty()) return 1; // 1.0.0 > 1.0.0-beta
	if (b.pre.empty()) return -1;
	return a.pre < b.pre ? -1 : 1;
}

std::string to_string(const Version& v) {
	return std::format("{}.{}.{}{}{}", v.major, v.minor, v.patch, v.pre.empty() ? "" : "-", v.pre);
}

namespace {

// "1", "1.2", "1.2.3", "1.x", "1.2.*": the parts given (-1 a wildcard / missing)
struct Partial {
	int parts[3] = { -1, -1, -1 };
	int given = 0;
	std::string pre;
};

std::optional<Partial> parse_partial(std::string_view text) {
	if (text.starts_with('v')) text.remove_prefix(1);
	Partial p;
	if (const size_t dash = text.find('-'); dash != std::string_view::npos) {
		p.pre = std::string(text.substr(dash + 1));
		text = text.substr(0, dash);
	}
	if (text.empty() || text == "*" || text == "x" || text == "X") return p;
	int n = 0;
	while (!text.empty()) {
		if (n == 3) return std::nullopt;
		const size_t dot = text.find('.');
		const std::string_view part = text.substr(0, dot);
		if (part == "*" || part == "x" || part == "X") {
			p.parts[n++] = -1;
			break;
		}
		if (part.empty() || !std::all_of(part.begin(), part.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)); })) return std::nullopt;
		p.parts[n++] = std::atoi(std::string(part).c_str());
		p.given = n;
		if (dot == std::string_view::npos) break;
		text = text.substr(dot + 1);
	}
	return p;
}

Version floor_of(const Partial& p) {
	Version v;
	v.major = std::max(0, p.parts[0]);
	v.minor = std::max(0, p.parts[1]);
	v.patch = std::max(0, p.parts[2]);
	v.pre = p.pre;
	return v;
}

// one comparator: "^1.2", "~1.2", ">=1.0", "<2", "=1.2.3", "1.x"; nullopt when it cannot be read
std::optional<bool> comparator(const Version& v, std::string_view c) {
	std::string_view op;
	for (std::string_view o : { ">=", "<=", ">", "<", "=", "^", "~" }) {
		if (c.starts_with(o)) {
			op = o;
			break;
		}
	}
	const auto p = parse_partial(c.substr(op.size()));
	if (!p) return std::nullopt;
	const Version lo = floor_of(*p);
	auto upper = [&](int part) {
		Version hi;
		if (part == 0) hi.major = lo.major + 1;
		else if (part == 1) {
			hi.major = lo.major;
			hi.minor = lo.minor + 1;
		} else {
			hi.major = lo.major;
			hi.minor = lo.minor;
			hi.patch = lo.patch + 1;
		}
		return hi;
	};
	// a pre-release satisfies a range only when the range names a pre-release of the same version
	if (!v.pre.empty() && (p->pre.empty() || v.major != lo.major || v.minor != lo.minor || v.patch != lo.patch)) return false;
	if (op == ">=") return compare(v, lo) >= 0;
	if (op == ">") return compare(v, lo) > 0;
	if (op == "<=") return compare(v, lo) <= 0;
	if (op == "<") return compare(v, lo) < 0;
	if (op == "^") {
		// the first part that is not 0 stays: ^1.2 = >=1.2.0 <2, ^0.3 = >=0.3.0 <0.4, ^0.0.4 = 0.0.4
		int keep = 0;
		if (lo.major == 0 && p->given >= 2) keep = (lo.minor == 0 && p->given >= 3) ? 2 : 1;
		if (p->given == 0) return true;
		return compare(v, lo) >= 0 && compare(v, upper(keep)) < 0;
	}
	if (op == "~") {
		if (p->given == 0) return true;
		return compare(v, lo) >= 0 && compare(v, upper(p->given >= 2 ? 1 : 0)) < 0;
	}
	// "=" or none: exact when every part is given, else the given parts match
	if (p->given == 3) return compare(v, lo) == 0;
	if (p->given >= 1 && v.major != lo.major) return false;
	if (p->given >= 2 && v.minor != lo.minor) return false;
	return true;
}

std::vector<std::string_view> split_spaces(std::string_view text) {
	std::vector<std::string_view> out;
	size_t i = 0;
	while (i < text.size()) {
		while (i < text.size() && text[i] == ' ') ++i;
		const size_t start = i;
		while (i < text.size() && text[i] != ' ') ++i;
		if (i > start) out.push_back(text.substr(start, i - start));
	}
	return out;
}

std::optional<bool> range_holds(const Version& v, std::string_view range) {
	bool any = false;
	size_t start = 0;
	while (start <= range.size()) {
		size_t bar = range.find("||", start);
		const std::string_view alt = range.substr(start, bar == std::string_view::npos ? std::string_view::npos : bar - start);
		std::vector<std::string_view> parts = split_spaces(alt);
		// ">= 1.0": an operator apart from its version
		std::vector<std::string> joined;
		for (size_t k = 0; k < parts.size(); ++k) {
			if ((parts[k] == ">=" || parts[k] == "<=" || parts[k] == ">" || parts[k] == "<" || parts[k] == "=" || parts[k] == "^" || parts[k] == "~") && k + 1 < parts.size()) {
				joined.push_back(std::string(parts[k]) + std::string(parts[k + 1]));
				++k;
			} else {
				joined.emplace_back(parts[k]);
			}
		}
		if (joined.empty()) return std::nullopt;
		bool all = true;
		for (const std::string& c : joined) {
			const auto r = comparator(v, c);
			if (!r) return std::nullopt;
			all = all && *r;
		}
		any = any || all;
		if (bar == std::string_view::npos) break;
		start = bar + 2;
	}
	return any;
}

} // namespace

bool satisfies(const Version& v, std::string_view range) {
	const auto r = range_holds(v, range);
	return r && *r;
}

bool valid_range(std::string_view range) { return range_holds(Version{}, range).has_value(); }

// ===========================================================================
//  names
// ===========================================================================

bool valid_id(std::string_view id) {
	if (id.size() < 3 || id.size() > 128) return false;
	int parts = 0;
	size_t start = 0;
	while (start <= id.size()) {
		const size_t dot = id.find('.', start);
		const std::string_view part = id.substr(start, dot == std::string_view::npos ? std::string_view::npos : dot - start);
		if (part.empty() || part.front() == '-' || part.back() == '-') return false;
		for (char c : part)
			if (!(std::islower(static_cast<unsigned char>(c)) || std::isdigit(static_cast<unsigned char>(c)) || c == '-')) return false;
		++parts;
		if (dot == std::string_view::npos) break;
		start = dot + 1;
	}
	// the store's own folders next to <id>/ (an update's <id>.new, <id>.old): never another plugin's
	if (parts > 2 && (id.ends_with(".new") || id.ends_with(".old") || id.ends_with(".removed"))) return false;
	return parts >= 2;
}

namespace {

bool valid_host(std::string_view host) {
	if (host.starts_with("*.")) host.remove_prefix(2);
	if (host.empty() || host.size() > 253) return false;
	for (char c : host)
		if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '.' || c == ':')) return false;
	return host.front() != '.' && host.back() != '.';
}

} // namespace

bool known_permission(std::string_view p) {
	if (p == "fs:workspace" || p == "fs:any" || p == "process:spawn" || p == "ai:sessions" || p == "commands" || p == "secrets" || p == "native") return true;
	if (p.starts_with("network:")) return valid_host(p.substr(8));
	return false;
}

std::string permission_label(std::string_view p) {
	if (p == "fs:workspace") return "Read and change the files of your workspace";
	if (p == "fs:any") return "Read and change any file on this computer";
	if (p == "process:spawn") return "Run programs on this computer";
	if (p == "ai:sessions") return "Read your AI conversations and send messages to your bots";
	if (p == "commands") return "Run Odin's own commands and other plugins' (whatever a menu or a shortcut can do)";
	if (p == "secrets") return "Keep secrets in the system keychain";
	if (p == "native") return "Run its own native code (not sandboxed)";
	if (p.starts_with("network:")) return std::format("Connect to {}", p.substr(8));
	return std::string(p);
}

bool known_activation(std::string_view a) {
	if (a == "onStartup" || a == "*") return true;
	for (std::string_view prefix : { "onCommand:", "onLanguage:", "onEvent:", "workspaceContains:" }) {
		if (a.starts_with(prefix)) return a.size() > prefix.size();
	}
	return false;
}

bool safe_relative(std::string_view path) {
	if (path.empty() || path.front() == '/' || path.front() == '\\') return false;
	if (path.find('\\') != std::string_view::npos || path.find(':') != std::string_view::npos) return false;
	if (path.find('\0') != std::string_view::npos) return false;
	size_t start = 0;
	while (start <= path.size()) {
		const size_t slash = path.find('/', start);
		const std::string_view part = path.substr(start, slash == std::string_view::npos ? std::string_view::npos : slash - start);
		if (part == "..") return false;
		if (slash == std::string_view::npos) break;
		start = slash + 1;
	}
	return true;
}

// ===========================================================================
//  the manifest
// ===========================================================================

bool Contributes::empty() const {
	return themes.empty() && snippets.empty() && keybindings.empty() && languages.empty() && lsp.empty() && dap.empty() && engines.empty() &&
		bots.empty() && skills.empty() && flows.empty() && routines.empty() && run.empty() && mcp.empty() && commands.empty();
}

const Setting* Manifest::setting(std::string_view key) const {
	for (const Setting& s : settings)
		if (s.key == key) return &s;
	return nullptr;
}

namespace {

class Reader {
public:
	explicit Reader(ParseResult& out) : out_(out) {}

	void error(std::string text) { out_.errors.push_back(std::move(text)); }
	void warn(std::string text) { out_.warnings.push_back(std::move(text)); }

	std::string string(const Json& j, std::string_view key, std::string_view where, bool required = false) {
		const Json& v = j[key];
		if (v.is_null()) {
			if (required) error(std::format("{}: \"{}\" is missing", where, key));
			return {};
		}
		if (!v.is_string()) {
			error(std::format("{}: \"{}\" must be a string", where, key));
			return {};
		}
		if (required && v.as_string().empty()) error(std::format("{}: \"{}\" is empty", where, key));
		return v.as_string();
	}
	std::vector<std::string> strings(const Json& j, std::string_view key, std::string_view where) {
		std::vector<std::string> out;
		const Json& v = j[key];
		if (v.is_null()) return out;
		if (v.is_string()) { // one item for a list
			out.push_back(v.as_string());
			return out;
		}
		if (!v.is_array()) {
			error(std::format("{}: \"{}\" must be a list of strings", where, key));
			return out;
		}
		for (const Json& item : v.items()) {
			if (!item.is_string()) {
				error(std::format("{}: \"{}\" must be a list of strings", where, key));
				return {};
			}
			out.push_back(item.as_string());
		}
		return out;
	}
	// env as a list of "NAME=value" or a table { NAME = "value" }
	std::vector<std::string> env(const Json& j, std::string_view where) {
		const Json& v = j["env"];
		if (v.is_object()) {
			std::vector<std::string> out;
			for (const auto& [k, value] : v.members()) {
				if (!value.is_string()) {
					error(std::format("{}: env.{} must be a string", where, k));
					continue;
				}
				out.push_back(k + "=" + value.as_string());
			}
			return out;
		}
		std::vector<std::string> out = strings(j, "env", where);
		for (const std::string& e : out)
			if (e.find('=') == std::string::npos || e.front() == '=') error(std::format("{}: env \"{}\" is not NAME=value", where, e));
		return out;
	}
	// a list of tables (one table for a list of one)
	std::vector<const Json*> tables(const Json& c, std::string_view key) {
		std::vector<const Json*> out;
		const Json& v = c[key];
		if (v.is_null()) return out;
		if (v.is_object()) {
			out.push_back(&v);
			return out;
		}
		if (!v.is_array()) {
			error(std::format("[contributes] {} must be a list of tables", key));
			return out;
		}
		for (const Json& item : v.items()) {
			if (!item.is_object()) {
				error(std::format("[contributes] {} must be a list of tables", key));
				return {};
			}
			out.push_back(&item);
		}
		return out;
	}
	void paths(const std::vector<std::string>& list, std::string_view what) {
		for (const std::string& p : list)
			if (!safe_relative(p)) error(std::format("[contributes] {}: \"{}\" is not a path inside the package", what, p));
	}

private:
	ParseResult& out_;
};

bool valid_engine_id(std::string_view id) {
	if (id.empty() || id.size() > 64) return false;
	return std::all_of(id.begin(), id.end(), [](char c) { return std::islower(static_cast<unsigned char>(c)) || std::isdigit(static_cast<unsigned char>(c)) || c == '-' || c == '_'; });
}

} // namespace

ParseResult parse_manifest(std::string_view toml) {
	ParseResult out;
	std::string toml_error;
	const auto doc = parse_toml(toml, &toml_error);
	if (!doc) {
		out.errors.push_back(std::string(kManifestFile) + ": " + toml_error);
		return out;
	}
	const Json& j = *doc;
	Reader r(out);
	Manifest m;
	m.id = r.string(j, "id", "the manifest", true);
	if (!m.id.empty() && !valid_id(m.id)) r.error(std::format("\"{}\" is not a plugin id: publisher.name, lower case letters, digits and '-'", m.id));
	m.name = r.string(j, "name", "the manifest", true);
	m.version = r.string(j, "version", "the manifest", true);
	if (!m.version.empty() && !parse_version(m.version)) r.error(std::format("\"{}\" is not a version (major.minor.patch)", m.version));
	m.description = r.string(j, "description", "the manifest");
	m.publisher = r.string(j, "publisher", "the manifest");
	const std::string prefix = m.id.substr(0, m.id.find('.'));
	if (m.publisher.empty()) m.publisher = prefix;
	else if (!m.id.empty() && m.publisher != prefix) r.warn(std::format("the publisher \"{}\" is not the id's first part (\"{}\")", m.publisher, prefix));
	m.license = r.string(j, "license", "the manifest");
	m.icon = r.string(j, "icon", "the manifest");
	m.repository = r.string(j, "repository", "the manifest");
	if (j.has("odin")) m.odin = r.string(j, "odin", "the manifest");
	else r.warn("\"odin\" (the plugin API it needs) is missing: \"^1\" assumed");
	if (!valid_range(m.odin)) r.error(std::format("\"odin = {}\" is not a version range", Json::quote(m.odin)));
	else if (!satisfies(*parse_version(kApiVersion), m.odin)) r.error(std::format("it needs the plugin API {}, this Odin has {}", m.odin, kApiVersion));
	m.main = r.string(j, "main", "the manifest");
	if (!m.main.empty() && !safe_relative(m.main)) r.error(std::format("main \"{}\" is not a path inside the package", m.main));
	if (j["native"].is_object()) {
		for (const auto& [platform, file] : j["native"].members()) {
			if (!file.is_string() || !safe_relative(file.as_string())) r.error(std::format("native.{} is not a path inside the package", platform));
			else m.native.emplace_back(platform, file.as_string());
		}
	} else if (!j["native"].is_null()) {
		r.error("native must be a table: { \"<os>-<arch>\" = \"bin/tool\" }");
	}
	m.permissions = r.strings(j, "permissions", "the manifest");
	for (const std::string& p : m.permissions)
		if (!known_permission(p)) r.error(std::format("\"{}\" is not a permission (fs:workspace, fs:any, process:spawn, network:<host>, ai:sessions, commands, secrets, native)", p));
	if (!m.native.empty() && std::find(m.permissions.begin(), m.permissions.end(), "native") == m.permissions.end())
		r.error("a plugin with native executables must ask for the \"native\" permission");
	if (!m.native.empty() && !m.main.empty()) r.warn("main runs, and Odin does not start the native program: a plugin has one of them");
	m.activation = r.strings(j, "activation", "the manifest");
	for (const std::string& a : m.activation)
		if (!known_activation(a)) r.error(std::format("\"{}\" is not an activation event (onStartup, onCommand:<id>, onLanguage:<id>, onEvent:<kind>, workspaceContains:<glob>)", a));

	const Json& c = j["contributes"];
	if (!c.is_null() && !c.is_object()) r.error("[contributes] must be a table");
	Contributes& k = m.contributes;
	k.themes = r.strings(c, "themes", "[contributes] themes");
	r.paths(k.themes, "themes");
	for (const Json* t : r.tables(c, "snippets")) {
		SnippetFile s;
		s.language = r.string(*t, "language", "[contributes] snippets");
		s.path = r.string(*t, "path", "[contributes] snippets", true);
		if (!s.path.empty() && !safe_relative(s.path)) r.error(std::format("[contributes] snippets: \"{}\" is not a path inside the package", s.path));
		k.snippets.push_back(std::move(s));
	}
	for (const Json* t : r.tables(c, "keybindings")) {
		Keybinding b;
		b.command = r.string(*t, "command", "[contributes] keybindings", true);
		b.keys = r.string(*t, "keys", "[contributes] keybindings", true);
		k.keybindings.push_back(std::move(b));
	}
	for (const Json* t : r.tables(c, "languages")) {
		LanguageDecl l;
		l.id = r.string(*t, "id", "[contributes] languages", true);
		l.extensions = r.strings(*t, "extensions", "[contributes] languages");
		l.filenames = r.strings(*t, "filenames", "[contributes] languages");
		l.grammar = r.string(*t, "grammar", "[contributes] languages");
		l.configuration = r.string(*t, "configuration", "[contributes] languages");
		for (const std::string* path : { &l.grammar, &l.configuration })
			if (!path->empty() && !safe_relative(*path)) r.error(std::format("[contributes] languages: \"{}\" is not a path inside the package", *path));
		k.languages.push_back(std::move(l));
	}
	for (const Json* t : r.tables(c, "lsp")) {
		LspServer s;
		s.id = r.string(*t, "id", "[contributes] lsp", true);
		s.name = r.string(*t, "name", "[contributes] lsp");
		s.command = r.string(*t, "command", "[contributes] lsp", true);
		s.args = r.strings(*t, "args", "[contributes] lsp");
		s.languages = r.strings(*t, "languages", "[contributes] lsp");
		if (s.languages.empty()) r.warn(std::format("LSP server \"{}\" names no languages: it serves no file", s.id));
		k.lsp.push_back(std::move(s));
	}
	for (const Json* t : r.tables(c, "dap")) {
		DapAdapter d;
		d.type = r.string(*t, "type", "[contributes] dap", true);
		d.command = r.string(*t, "command", "[contributes] dap", true);
		d.args = r.strings(*t, "args", "[contributes] dap");
		d.languages = r.strings(*t, "languages", "[contributes] dap");
		k.dap.push_back(std::move(d));
	}
	for (const Json* t : r.tables(c, "engines")) {
		AcpEngine e;
		e.id = r.string(*t, "id", "[contributes] engines", true);
		if (!e.id.empty() && !valid_engine_id(e.id)) r.error(std::format("engine id \"{}\": lower case letters, digits, '-' and '_'", e.id));
		e.name = r.string(*t, "name", "[contributes] engines");
		if (e.name.empty()) e.name = e.id;
		e.command = r.string(*t, "command", "[contributes] engines", true);
		e.args = r.strings(*t, "args", "[contributes] engines");
		e.env = r.env(*t, "[contributes] engines");
		k.engines.push_back(std::move(e));
	}
	k.bots = r.strings(c, "bots", "[contributes] bots");
	r.paths(k.bots, "bots");
	k.skills = r.strings(c, "skills", "[contributes] skills");
	r.paths(k.skills, "skills");
	k.flows = r.strings(c, "flows", "[contributes] flows");
	r.paths(k.flows, "flows");
	if (!c["routines"].is_null()) {
		k.routines = r.string(c, "routines", "[contributes]");
		if (!k.routines.empty() && !safe_relative(k.routines)) r.error(std::format("[contributes] routines: \"{}\" is not a path inside the package", k.routines));
	}
	for (const Json* t : r.tables(c, "run")) {
		RunTarget rt;
		rt.name = r.string(*t, "name", "[contributes] run", true);
		rt.command = r.string(*t, "command", "[contributes] run", true);
		rt.cwd = r.string(*t, "cwd", "[contributes] run");
		rt.env = r.env(*t, "[contributes] run");
		k.run.push_back(std::move(rt));
	}
	for (const Json* t : r.tables(c, "mcp")) {
		McpServer s;
		s.name = r.string(*t, "name", "[contributes] mcp", true);
		if (s.name == "odin") r.error("[contributes] mcp: \"odin\" is the editor's own server's name");
		s.command = r.string(*t, "command", "[contributes] mcp", true);
		s.args = r.strings(*t, "args", "[contributes] mcp");
		s.env = r.env(*t, "[contributes] mcp");
		k.mcp.push_back(std::move(s));
	}
	for (const Json* t : r.tables(c, "commands")) {
		CommandDecl d;
		d.id = r.string(*t, "id", "[contributes] commands", true);
		d.title = r.string(*t, "title", "[contributes] commands", true);
		d.when = r.string(*t, "when", "[contributes] commands");
		if (!d.id.empty() && !m.id.empty() && !d.id.starts_with(m.id + ".")) r.error(std::format("command \"{}\" must start with the plugin's id (\"{}.\")", d.id, m.id));
		k.commands.push_back(std::move(d));
	}
	if (!k.commands.empty() && !m.has_code()) r.warn("it declares commands but has no code (main): they do nothing");

	const Json& settings = j["settings"];
	if (!settings.is_null() && !settings.is_object()) r.error("[settings] must be a table");
	for (const auto& [key, v] : settings.members()) {
		Setting s;
		s.key = key;
		if (!v.is_object()) {
			r.error(std::format("[settings] \"{}\" must be a table {{ type, default, description }}", key));
			continue;
		}
		s.type = r.string(v, "type", std::format("[settings] {}", key));
		if (s.type.empty()) s.type = "string";
		if (s.type != "string" && s.type != "number" && s.type != "integer" && s.type != "boolean" && s.type != "array")
			r.error(std::format("[settings] {}: \"{}\" is not a type (string, number, integer, boolean, array)", key, s.type));
		s.default_value = v["default"];
		s.description = r.string(v, "description", std::format("[settings] {}", key));
		s.choices = r.strings(v, "enum", std::format("[settings] {}", key));
		const Json& d = s.default_value;
		const bool fits = d.is_null() || (s.type == "string" && d.is_string()) || ((s.type == "number" || s.type == "integer") && d.is_number()) ||
			(s.type == "boolean" && d.is_bool()) || (s.type == "array" && d.is_array());
		if (!fits) r.error(std::format("[settings] {}: the default is not a {}", key, s.type));
		m.settings.push_back(std::move(s));
	}
	if (m.contributes.empty() && !m.has_code()) r.warn("it adds nothing: no [contributes] and no code");
	if (out.errors.empty()) out.manifest = std::move(m);
	return out;
}

std::vector<std::string> describe_contributions(const Manifest& m) {
	std::vector<std::string> out;
	const Contributes& c = m.contributes;
	auto join = [](const std::vector<std::string>& list) {
		std::string s;
		for (const std::string& i : list) s += (s.empty() ? "" : ", ") + i;
		return s;
	};
	auto plural = [](size_t n, std::string_view one, std::string_view many) { return std::format("{} {}", n, n == 1 ? one : many); };
	if (!c.themes.empty()) out.push_back("Themes: " + join(c.themes));
	for (const SnippetFile& s : c.snippets) out.push_back(std::format("Snippets ({}): {}", s.language.empty() ? "every language" : s.language, s.path));
	for (const Keybinding& b : c.keybindings) out.push_back(std::format("Keybinding: {} runs {}", b.keys, b.command));
	for (const LanguageDecl& l : c.languages) out.push_back(std::format("Language: {}", l.id));
	for (const LspServer& s : c.lsp) out.push_back(std::format("Language server: {} ({}){}", s.name.empty() ? s.id : s.name, s.command, s.languages.empty() ? "" : " for " + join(s.languages)));
	for (const DapAdapter& d : c.dap) out.push_back(std::format("Debug adapter: {} ({})", d.type, d.command));
	for (const AcpEngine& e : c.engines) out.push_back(std::format("AI engine: {} ({})", e.name, e.command));
	if (!c.bots.empty()) out.push_back("Bots: " + join(c.bots));
	if (!c.skills.empty()) out.push_back("Skills: " + join(c.skills));
	if (!c.flows.empty()) out.push_back("Flows: " + join(c.flows));
	if (!c.routines.empty()) out.push_back("Routines: " + c.routines);
	for (const RunTarget& t : c.run) out.push_back(std::format("Run target: {} ({})", t.name, t.command));
	for (const McpServer& s : c.mcp) out.push_back(std::format("MCP server for bots: {} ({})", s.name, s.command));
	if (!c.commands.empty()) out.push_back(plural(c.commands.size(), "command", "commands") + ": " + [&] {
		std::vector<std::string> t;
		for (const CommandDecl& d : c.commands) t.push_back(d.title);
		return join(t);
	}());
	if (!m.settings.empty()) out.push_back(plural(m.settings.size(), "setting", "settings"));
	return out;
}

std::vector<std::string> new_permissions(const std::vector<std::string>& requested, const std::vector<std::string>& granted) {
	std::vector<std::string> out;
	for (const std::string& p : requested)
		if (std::find(granted.begin(), granted.end(), p) == granted.end() && std::find(out.begin(), out.end(), p) == out.end()) out.push_back(p);
	return out;
}

// ===========================================================================
//  files
// ===========================================================================

bool glob_match(std::string_view pattern, std::string_view name) {
	size_t p = 0, n = 0, star = std::string_view::npos, mark = 0;
	while (n < name.size()) {
		if (p < pattern.size() && (pattern[p] == '?' || pattern[p] == name[n]) && pattern[p] != '*') {
			++p;
			++n;
		} else if (p < pattern.size() && pattern[p] == '*') {
			star = p++;
			mark = n;
		} else if (star != std::string_view::npos) {
			p = star + 1;
			n = ++mark;
		} else {
			return false;
		}
	}
	while (p < pattern.size() && pattern[p] == '*') ++p;
	return p == pattern.size();
}

std::vector<fs::path> expand(const fs::path& root, std::string_view pattern, bool dirs) {
	std::vector<fs::path> out;
	if (!safe_relative(pattern)) return out;
	const size_t slash = pattern.rfind('/');
	const std::string_view folder = slash == std::string_view::npos ? std::string_view() : pattern.substr(0, slash);
	const std::string_view name = slash == std::string_view::npos ? pattern : pattern.substr(slash + 1);
	if (folder.find_first_of("*?") != std::string_view::npos) return out; // wildcards in the last part only
	const fs::path dir = folder.empty() ? root : root / fs::path(std::string(folder));
	std::error_code ec;
	if (name.find_first_of("*?") == std::string_view::npos) {
		const fs::path one = dir / std::string(name);
		const fs::file_status st = fs::symlink_status(one, ec);
		if (!ec && (dirs ? fs::is_directory(st) : fs::is_regular_file(st))) out.push_back(one);
		return out;
	}
	for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
		const std::string file = it->path().filename().string();
		if (file.starts_with('.')) continue;
		std::error_code e2;
		const fs::file_status st = it->symlink_status(e2); // a link in a package is not followed
		if (e2 || !(dirs ? fs::is_directory(st) : fs::is_regular_file(st))) continue;
		if (glob_match(name, file)) out.push_back(it->path());
	}
	std::sort(out.begin(), out.end());
	return out;
}

// ===========================================================================
//  activation
// ===========================================================================

bool activates_on(const Manifest& m, std::string_view event, const std::function<bool(std::string_view)>& contains) {
	for (const std::string& a : m.activation) {
		if (a == "*" || a == event) return true;
		if (event == "workspaceContains" && a.starts_with("workspaceContains:") && contains && contains(std::string_view(a).substr(18))) return true;
	}
	return false;
}

bool when_holds(std::string_view when, const std::function<bool(std::string_view)>& contains) {
	if (when.empty()) return true;
	bool negate = false;
	if (when.starts_with('!')) {
		negate = true;
		when.remove_prefix(1);
	}
	if (when.starts_with("workspaceContains:")) {
		const bool holds = contains && contains(when.substr(18));
		return negate ? !holds : holds;
	}
	return true;
}

std::vector<std::string> parse_recommendations(std::string_view toml) {
	std::vector<std::string> out;
	const auto doc = parse_toml(toml);
	if (!doc) return out;
	const Json& list = (*doc)["recommended"].is_array() ? (*doc)["recommended"] : (*doc)["plugins"]["recommended"];
	for (const Json& v : list.items()) {
		if (v.is_string() && valid_id(v.as_string()) && std::find(out.begin(), out.end(), v.as_string()) == out.end()) out.push_back(v.as_string());
	}
	return out;
}

} // namespace ed::plugins
