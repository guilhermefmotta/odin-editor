// The editor's one JSON value (LSP, DAP, Claude Code hooks and transcripts): parse, read, build, dump.
// Objects keep insertion order (a vector of pairs: the objects we see are small, lookup is a linear scan).
// Lenient and exception-free: a malformed document gives std::nullopt, reads of missing members give null.
#pragma once

#include <cstddef>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace ed {

class Json {
public:
	using Array = std::vector<Json>;
	using Member = std::pair<std::string, Json>;
	using Object = std::vector<Member>;

	enum class Type { Null, Bool, Number, String, Array, Object };

	Json() = default;
	Json(std::nullptr_t) {}
	Json(bool value) : value_(value) {}
	Json(int value) : value_(static_cast<double>(value)) {}
	Json(long value) : value_(static_cast<double>(value)) {}
	Json(long long value) : value_(static_cast<double>(value)) {}
	Json(unsigned value) : value_(static_cast<double>(value)) {}
	Json(unsigned long value) : value_(static_cast<double>(value)) {}
	Json(unsigned long long value) : value_(static_cast<double>(value)) {}
	Json(double value) : value_(value) {}
	Json(const char* value) : value_(std::string(value)) {}
	Json(std::string_view value) : value_(std::string(value)) {}
	Json(std::string value) : value_(std::move(value)) {}
	Json(Array value) : value_(std::move(value)) {}
	Json(Object value) : value_(std::move(value)) {}

	// Json::object({ {"a", 1}, {"b", "x"} })
	static Json object(std::initializer_list<Member> members = {}) { return Json(Object(members)); }
	static Json array(std::initializer_list<Json> items = {}) { return Json(Array(items)); }

	Type type() const { return static_cast<Type>(value_.index()); }
	bool is_null() const { return type() == Type::Null; }
	bool is_bool() const { return type() == Type::Bool; }
	bool is_number() const { return type() == Type::Number; }
	bool is_string() const { return type() == Type::String; }
	bool is_array() const { return type() == Type::Array; }
	bool is_object() const { return type() == Type::Object; }

	// the value, or the fallback when it is another type
	bool as_bool(bool fallback = false) const;
	double as_number(double fallback = 0.0) const;
	int as_int(int fallback = 0) const { return is_number() ? static_cast<int>(as_number()) : fallback; }
	// the string, or "" when not a string
	const std::string& as_string() const;
	std::string as_string_or(std::string_view fallback) const;

	// empty for other types
	const Array& items() const;
	const Object& members() const;
	size_t size() const;

	// a member / an item, or a shared null when missing (never inserts)
	const Json& operator[](std::string_view key) const;
	const Json& operator[](size_t index) const;
	const Json& at(size_t index) const { return (*this)[index]; }
	bool has(std::string_view key) const;

	// builders (turn a non-object / non-array into an empty one first)
	Json& set(std::string key, Json value);
	Json& push(Json value);
	// the member `key`, created as null when missing: `args.member("source").set("path", p)`
	Json& member(std::string_view key);

	std::string dump() const;
	void dump_to(std::string& out) const;
	static std::optional<Json> parse(std::string_view text);
	// the same, the top-level members named in `skip` left out unread (checked only for their
	// brackets and quotes): a transcript line's bulky fields nobody reads cost a scan, not a tree
	static std::optional<Json> parse_skipping(std::string_view text, std::initializer_list<std::string_view> skip);
	// "\"text\"" with the escapes JSON needs
	static std::string quote(std::string_view text);

private:
	std::variant<std::nullptr_t, bool, double, std::string, Array, Object> value_{ nullptr };
};

// appends `text` quoted and escaped for JSON
void append_quoted(std::string& out, std::string_view text);

} // namespace ed
