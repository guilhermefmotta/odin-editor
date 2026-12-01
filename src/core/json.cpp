#include "core/json.hpp"
#include <algorithm>

#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace ed {

namespace {

const Json kNull;
const std::string kEmptyString;
const Json::Array kEmptyArray;
const Json::Object kEmptyObject;

constexpr uint32_t kReplacement = 0xFFFD;

void append_utf8(std::string& out, uint32_t cp) {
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

// Recursive descent, one pass over the text (linear); depth-limited so hostile input cannot blow the stack.
class Parser {
public:
	explicit Parser(std::string_view text, std::initializer_list<std::string_view> skip = {}) : s_(text), skip_(skip) {}

	std::optional<Json> document() {
		Json value;
		if (!parse_value(value, 0)) return std::nullopt;
		skip_ws();
		if (i_ != s_.size()) return std::nullopt;
		return value;
	}

private:
	static constexpr int kMaxDepth = 256;

	void skip_ws() {
		while (i_ < s_.size() && (s_[i_] == ' ' || s_[i_] == '\t' || s_[i_] == '\n' || s_[i_] == '\r')) ++i_;
	}

	bool consume(std::string_view word) {
		if (s_.substr(i_, word.size()) != word) return false;
		i_ += word.size();
		return true;
	}

	bool parse_value(Json& out, int depth) {
		if (depth > kMaxDepth) return false;
		skip_ws();
		if (i_ >= s_.size()) return false;
		switch (s_[i_]) {
		case '{': return parse_object(out, depth);
		case '[': return parse_array(out, depth);
		case '"': {
			std::string text;
			if (!parse_string(text)) return false;
			out = Json(std::move(text));
			return true;
		}
		case 't': out = Json(true); return consume("true");
		case 'f': out = Json(false); return consume("false");
		case 'n': out = Json(); return consume("null");
		default: return parse_number(out);
		}
	}

	static bool number_char(char c) { return (c >= '0' && c <= '9') || c == '.' || c == 'e' || c == 'E' || c == '-' || c == '+'; }

	bool parse_number(Json& out) {
		const size_t start = i_;
		while (i_ < s_.size() && number_char(s_[i_])) ++i_;
		const size_t length = i_ - start;
		if (length == 0) return false;
		// strtod needs a terminated string: a stack buffer for the usual short number
		char small[64];
		std::string large;
		const char* text = small;
		if (length < sizeof(small)) {
			std::memcpy(small, s_.data() + start, length);
			small[length] = '\0';
		} else {
			large.assign(s_.substr(start, length));
			text = large.c_str();
		}
		char* end = nullptr;
		const double value = std::strtod(text, &end);
		if (end != text + length) return false;
		out = Json(value);
		return true;
	}

	bool parse_hex4(uint32_t& out) {
		if (i_ + 4 > s_.size()) return false;
		out = 0;
		for (int k = 0; k < 4; ++k) {
			const char c = s_[i_++];
			out <<= 4;
			if (c >= '0' && c <= '9') out |= static_cast<uint32_t>(c - '0');
			else if (c >= 'a' && c <= 'f') out |= static_cast<uint32_t>(c - 'a' + 10);
			else if (c >= 'A' && c <= 'F') out |= static_cast<uint32_t>(c - 'A' + 10);
			else return false;
		}
		return true;
	}

	// after "\u": one code point, joining a surrogate pair; a lone surrogate becomes U+FFFD
	bool parse_unicode_escape(std::string& out) {
		uint32_t cp;
		if (!parse_hex4(cp)) return false;
		if (cp >= 0xDC00 && cp <= 0xDFFF) {
			append_utf8(out, kReplacement);
			return true;
		}
		if (cp < 0xD800 || cp > 0xDBFF) {
			append_utf8(out, cp);
			return true;
		}
		if (s_.substr(i_, 2) != "\\u") {
			append_utf8(out, kReplacement);
			return true;
		}
		const size_t second = i_;
		i_ += 2;
		uint32_t low;
		if (!parse_hex4(low)) return false;
		if (low >= 0xDC00 && low <= 0xDFFF) {
			append_utf8(out, 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00));
		} else {
			// not a low surrogate: the high one is lone, the next escape is read on its own
			append_utf8(out, kReplacement);
			i_ = second;
		}
		return true;
	}

	bool parse_string(std::string& out) {
		++i_; // "
		while (i_ < s_.size()) {
			// copy the run up to the next quote or backslash in one go
			size_t run = i_;
			while (run < s_.size() && s_[run] != '"' && s_[run] != '\\') ++run;
			out.append(s_.data() + i_, run - i_);
			i_ = run;
			if (i_ >= s_.size()) return false;
			const char c = s_[i_++];
			if (c == '"') return true;
			if (i_ >= s_.size()) return false;
			const char e = s_[i_++];
			switch (e) {
			case '"': out += '"'; break;
			case '\\': out += '\\'; break;
			case '/': out += '/'; break;
			case 'b': out += '\b'; break;
			case 'f': out += '\f'; break;
			case 'n': out += '\n'; break;
			case 'r': out += '\r'; break;
			case 't': out += '\t'; break;
			case 'u':
				if (!parse_unicode_escape(out)) return false;
				break;
			default: return false;
			}
		}
		return false;
	}

	bool parse_array(Json& out, int depth) {
		++i_; // [
		Json::Array items;
		skip_ws();
		if (i_ < s_.size() && s_[i_] == ']') {
			++i_;
			out = Json(std::move(items));
			return true;
		}
		for (;;) {
			Json value;
			if (!parse_value(value, depth + 1)) return false;
			items.push_back(std::move(value));
			skip_ws();
			if (i_ >= s_.size()) return false;
			if (s_[i_] == ',') {
				++i_;
				continue;
			}
			if (s_[i_] == ']') {
				++i_;
				out = Json(std::move(items));
				return true;
			}
			return false;
		}
	}

	// past a value without building it (a top-level member nobody reads): strings scanned for
	// their closing quote only, containers by their brackets; false on malformed input
	bool skip_value() {
		int depth = 0;
		for (;;) {
			skip_ws();
			if (i_ >= s_.size()) return false;
			const char c = s_[i_];
			if (c == '"') {
				++i_;
				for (;;) {
					const void* q = std::memchr(s_.data() + i_, '"', s_.size() - i_);
					if (!q) return false;
					size_t at = static_cast<size_t>(static_cast<const char*>(q) - s_.data());
					size_t slashes = 0;
					while (at - slashes > i_ && s_[at - slashes - 1] == '\\') ++slashes;
					i_ = at + 1;
					if (slashes % 2 == 0) break;
				}
			} else if (c == '{' || c == '[') {
				++depth;
				++i_;
				continue;
			} else if (c == '}' || c == ']') {
				if (depth == 0) return false;
				--depth;
				++i_;
			} else if (c == ',' || c == ':') {
				++i_;
				continue;
			} else {
				while (i_ < s_.size() && s_[i_] != ',' && s_[i_] != '}' && s_[i_] != ']' && s_[i_] != ' ' && s_[i_] != '\n' && s_[i_] != '\r' &&
					s_[i_] != '\t')
					++i_;
			}
			if (depth == 0) return true;
		}
	}

	bool parse_object(Json& out, int depth) {
		++i_; // {
		Json::Object members;
		skip_ws();
		if (i_ < s_.size() && s_[i_] == '}') {
			++i_;
			out = Json(std::move(members));
			return true;
		}
		for (;;) {
			skip_ws();
			if (i_ >= s_.size() || s_[i_] != '"') return false;
			std::string key;
			if (!parse_string(key)) return false;
			skip_ws();
			if (i_ >= s_.size() || s_[i_] != ':') return false;
			++i_;
			if (depth == 0 && skip_.size() && std::find(skip_.begin(), skip_.end(), std::string_view(key)) != skip_.end()) {
				if (!skip_value()) return false;
			} else {
				Json value;
				if (!parse_value(value, depth + 1)) return false;
				members.emplace_back(std::move(key), std::move(value));
			}
			// duplicate keys are kept; lookup finds the first (no rescan, so parsing stays linear)
			skip_ws();
			if (i_ >= s_.size()) return false;
			if (s_[i_] == ',') {
				++i_;
				continue;
			}
			if (s_[i_] == '}') {
				++i_;
				out = Json(std::move(members));
				return true;
			}
			return false;
		}
	}

	std::string_view s_;
	size_t i_ = 0;
	std::initializer_list<std::string_view> skip_;
};

} // namespace

bool Json::as_bool(bool fallback) const {
	const bool* v = std::get_if<bool>(&value_);
	return v ? *v : fallback;
}

double Json::as_number(double fallback) const {
	const double* v = std::get_if<double>(&value_);
	return v ? *v : fallback;
}

const std::string& Json::as_string() const {
	const std::string* v = std::get_if<std::string>(&value_);
	return v ? *v : kEmptyString;
}

std::string Json::as_string_or(std::string_view fallback) const {
	const std::string* v = std::get_if<std::string>(&value_);
	return v ? *v : std::string(fallback);
}

const Json::Array& Json::items() const {
	const Array* v = std::get_if<Array>(&value_);
	return v ? *v : kEmptyArray;
}

const Json::Object& Json::members() const {
	const Object* v = std::get_if<Object>(&value_);
	return v ? *v : kEmptyObject;
}

size_t Json::size() const {
	if (const Array* a = std::get_if<Array>(&value_)) return a->size();
	if (const Object* o = std::get_if<Object>(&value_)) return o->size();
	return 0;
}

const Json& Json::operator[](std::string_view key) const {
	if (const Object* o = std::get_if<Object>(&value_)) {
		for (const auto& [k, v] : *o) {
			if (k == key) return v;
		}
	}
	return kNull;
}

const Json& Json::operator[](size_t index) const {
	if (const Array* a = std::get_if<Array>(&value_); a && index < a->size()) return (*a)[index];
	return kNull;
}

bool Json::has(std::string_view key) const {
	for (const auto& member : members()) {
		if (member.first == key) return true;
	}
	return false;
}

Json& Json::member(std::string_view key) {
	if (!is_object()) value_ = Object();
	auto& object = std::get<Object>(value_);
	for (auto& [k, v] : object) {
		if (k == key) return v;
	}
	return object.emplace_back(std::string(key), Json()).second;
}

Json& Json::set(std::string key, Json value) {
	if (!is_object()) value_ = Object();
	auto& object = std::get<Object>(value_);
	for (auto& [k, v] : object) {
		if (k == key) {
			v = std::move(value);
			return *this;
		}
	}
	object.emplace_back(std::move(key), std::move(value));
	return *this;
}

Json& Json::push(Json value) {
	if (!is_array()) value_ = Array();
	std::get<Array>(value_).push_back(std::move(value));
	return *this;
}

void append_quoted(std::string& out, std::string_view text) {
	static constexpr char kHex[] = "0123456789abcdef";
	out += '"';
	size_t run = 0; // start of the pending run of plain characters
	for (size_t i = 0; i < text.size(); ++i) {
		const unsigned char c = static_cast<unsigned char>(text[i]);
		if (c >= 0x20 && c != '"' && c != '\\') continue;
		out.append(text.data() + run, i - run);
		run = i + 1;
		switch (c) {
		case '"': out += "\\\""; break;
		case '\\': out += "\\\\"; break;
		case '\n': out += "\\n"; break;
		case '\r': out += "\\r"; break;
		case '\t': out += "\\t"; break;
		case '\b': out += "\\b"; break;
		case '\f': out += "\\f"; break;
		default: {
			const char escape[] = { '\\', 'u', '0', '0', kHex[c >> 4], kHex[c & 0xF] };
			out.append(escape, sizeof(escape));
		}
		}
	}
	out.append(text.data() + run, text.size() - run);
	out += '"';
}

std::string Json::quote(std::string_view text) {
	std::string out;
	out.reserve(text.size() + 2);
	append_quoted(out, text);
	return out;
}

void Json::dump_to(std::string& out) const {
	switch (type()) {
	case Type::Null: out += "null"; break;
	case Type::Bool: out += std::get<bool>(value_) ? "true" : "false"; break;
	case Type::Number: {
		const double v = std::get<double>(value_);
		char buffer[32];
		if (std::isfinite(v) && v == std::floor(v) && std::fabs(v) < 9e15) {
			const auto r = std::to_chars(buffer, buffer + sizeof(buffer), static_cast<long long>(v));
			out.append(buffer, r.ptr);
		} else if (std::isfinite(v)) {
			const auto r = std::to_chars(buffer, buffer + sizeof(buffer), v);
			out.append(buffer, r.ptr);
		} else {
			out += "null";
		}
		break;
	}
	case Type::String: append_quoted(out, std::get<std::string>(value_)); break;
	case Type::Array: {
		out += '[';
		bool first = true;
		for (const auto& item : std::get<Array>(value_)) {
			if (!first) out += ',';
			first = false;
			item.dump_to(out);
		}
		out += ']';
		break;
	}
	case Type::Object: {
		out += '{';
		bool first = true;
		for (const auto& [key, value] : std::get<Object>(value_)) {
			if (!first) out += ',';
			first = false;
			append_quoted(out, key);
			out += ':';
			value.dump_to(out);
		}
		out += '}';
		break;
	}
	}
}

std::string Json::dump() const {
	std::string out;
	dump_to(out);
	return out;
}

std::optional<Json> Json::parse(std::string_view text) { return Parser(text).document(); }

std::optional<Json> Json::parse_skipping(std::string_view text, std::initializer_list<std::string_view> skip) {
	return Parser(text, skip).document();
}

} // namespace ed
