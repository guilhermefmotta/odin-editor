#include "core/config_plugins.hpp"

#include "core/config.hpp"
#include "core/files.hpp"
#include "core/toml_edit.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <map>

namespace ed {

namespace plugin_settings {

namespace {

std::vector<Schema>& schemas() {
	static std::vector<Schema> s;
	return s;
}

std::map<int, std::function<void()>>& listeners() {
	static std::map<int, std::function<void()>> l;
	return l;
}
int g_next_listener = 1;

void changed() {
	std::vector<std::function<void()>> now;
	for (const auto& [id, l] : listeners()) now.push_back(l);
	for (const auto& l : now) l();
}

std::string_view trim(std::string_view s) {
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
	return s;
}

// a TOML basic string from its opening quote: the text, `end` after its closing quote
std::string basic_string(std::string_view raw, size_t& end) {
	std::string out;
	size_t i = 1;
	for (; i < raw.size(); ++i) {
		const char c = raw[i];
		if (c == '\\' && i + 1 < raw.size()) {
			const char n = raw[++i];
			if (n == 'n') out += '\n';
			else if (n == 't') out += '\t';
			else if (n == 'r') out += '\r';
			else out += n;
			continue;
		}
		if (c == '"') break;
		out += c;
	}
	end = i + 1;
	return out;
}

bool integral(double v) { return std::fabs(v - std::round(v)) < 1e-9; }

} // namespace

const char* type_key(Type type) {
	switch (type) {
	case Type::String: return "string";
	case Type::Number: return "number";
	case Type::Bool: return "bool";
	case Type::Enum: return "enum";
	case Type::List: return "list";
	}
	return "string";
}

std::vector<Field> parse_fields(const Json& settings, std::string* warnings) {
	std::vector<Field> out;
	auto warn = [&](const std::string& text) {
		if (!warnings) return;
		if (!warnings->empty()) *warnings += "; ";
		*warnings += text;
	};
	for (const auto& [key, spec] : settings.members()) {
		if (key.empty()) continue;
		Field f;
		f.key = key;
		if (!spec.is_object()) { // "key = <default>": its type from the value
			f.default_value = spec;
			f.type = spec.is_bool() ? Type::Bool : spec.is_number() ? Type::Number : spec.is_array() ? Type::List : Type::String;
			f.integer = spec.is_number() && integral(spec.as_number());
			out.push_back(std::move(f));
			continue;
		}
		const std::string type = spec["type"].as_string_or("string");
		const Json& options = spec.has("values") ? spec["values"] : spec["enum"];
		if (type == "bool" || type == "boolean") f.type = Type::Bool;
		else if (type == "number" || type == "integer" || type == "float") {
			f.type = Type::Number;
			f.integer = type == "integer";
		} else if (type == "enum" || (type == "string" && options.is_array() && options.size() > 0)) f.type = Type::Enum;
		else if (type == "array" || type == "list") f.type = Type::List;
		else {
			if (type != "string") warn(key + ": unknown type \"" + type + "\" (read as string)");
			f.type = Type::String;
		}
		f.title = spec["title"].as_string();
		f.description = spec["description"].as_string();
		f.default_value = spec["default"];
		if (f.type == Type::Enum) {
			for (const Json& o : options.items()) {
				if (o.is_string()) f.options.push_back(o.as_string());
				else if (o.is_number()) f.options.push_back(toml_edit::number(o.as_number()));
			}
			if (f.options.empty()) {
				warn(key + ": an enum without values (read as string)");
				f.type = Type::String;
			}
		}
		if (f.type == Type::Number) {
			if (spec["minimum"].is_number() || spec["min"].is_number()) {
				f.has_min = true;
				f.min = (spec["minimum"].is_number() ? spec["minimum"] : spec["min"]).as_number();
			}
			if (spec["maximum"].is_number() || spec["max"].is_number()) {
				f.has_max = true;
				f.max = (spec["maximum"].is_number() ? spec["maximum"] : spec["max"]).as_number();
			}
			if (!f.integer && f.default_value.is_number() && integral(f.default_value.as_number()) && (!f.has_min || integral(f.min)) &&
				(!f.has_max || integral(f.max)))
				f.integer = true;
		}
		// a default of the wrong type: dropped
		if (!f.default_value.is_null()) {
			Json d = coerce(f, f.default_value);
			if (d.is_null()) warn(key + ": its default is not a " + type_key(f.type));
			f.default_value = std::move(d);
		}
		out.push_back(std::move(f));
	}
	return out;
}

Json coerce(const Field& field, const Json& value) {
	switch (field.type) {
	case Type::Bool:
		if (value.is_bool()) return value;
		if (value.is_string()) {
			if (value.as_string() == "true") return true;
			if (value.as_string() == "false") return false;
		}
		return Json();
	case Type::Number: {
		double v = 0;
		if (value.is_number()) v = value.as_number();
		else if (value.is_string() && !value.as_string().empty()) {
			char* end = nullptr;
			const std::string& s = value.as_string();
			v = std::strtod(s.c_str(), &end);
			if (!end || *end) return Json();
		} else return Json();
		if (field.has_min) v = std::max(v, field.min);
		if (field.has_max) v = std::min(v, field.max);
		if (field.integer) v = std::round(v);
		return Json(v);
	}
	case Type::Enum: {
		const std::string s = value.is_string() ? value.as_string() : value.is_number() ? toml_edit::number(value.as_number()) : std::string();
		if (std::find(field.options.begin(), field.options.end(), s) == field.options.end()) return Json();
		return Json(s);
	}
	case Type::List: {
		if (value.is_array()) return value;
		if (!value.is_string()) return Json();
		Json out = Json::array(); // "a, b"
		std::string_view rest = value.as_string();
		while (!rest.empty()) {
			const size_t comma = rest.find(',');
			if (const std::string_view one = trim(rest.substr(0, comma)); !one.empty()) out.push(std::string(one));
			rest = comma == std::string_view::npos ? std::string_view() : rest.substr(comma + 1);
		}
		return out;
	}
	case Type::String:
		if (value.is_string()) return value;
		if (value.is_number()) return Json(toml_edit::number(value.as_number()));
		if (value.is_bool()) return Json(value.as_bool() ? "true" : "false");
		return Json();
	}
	return Json();
}

Json effective(const Schema& schema, const Json& stored) {
	Json out = Json::object();
	for (const Field& f : schema.fields) {
		Json v = stored.has(f.key) ? coerce(f, stored[f.key]) : Json();
		if (v.is_null()) v = f.default_value;
		if (!v.is_null()) out.set(f.key, std::move(v));
	}
	for (const auto& [k, v] : stored.members())
		if (!out.has(k)) out.set(k, v);
	return out;
}

void set(Schema schema) {
	for (Schema& s : schemas()) {
		if (s.id == schema.id) {
			s = std::move(schema);
			changed();
			return;
		}
	}
	schemas().push_back(std::move(schema));
	changed();
}

bool remove(std::string_view id) {
	const size_t n = std::erase_if(schemas(), [&](const Schema& s) { return s.id == id; });
	if (n) changed();
	return n > 0;
}

const std::vector<Schema>& all() { return schemas(); }

const Schema* find(std::string_view id) {
	for (const Schema& s : schemas()) {
		if (s.id == id) return &s;
	}
	return nullptr;
}

int subscribe(std::function<void()> listener) {
	const int id = g_next_listener++;
	listeners()[id] = std::move(listener);
	return id;
}

void unsubscribe(int id) { listeners().erase(id); }

Json from_toml(std::string_view raw) {
	raw = trim(raw);
	if (raw.empty()) return Json("");
	if (raw.front() == '"') {
		size_t end = 0;
		return Json(basic_string(raw, end));
	}
	if (raw.front() == '\'') { // a literal string: no escapes
		const size_t close = raw.find('\'', 1);
		return Json(std::string(raw.substr(1, close == std::string_view::npos ? std::string_view::npos : close - 1)));
	}
	if (raw.front() == '[') {
		Json arr = Json::array();
		size_t i = 1;
		while (i < raw.size()) {
			const char c = raw[i];
			if (c == ']') break;
			if (c == '"') {
				size_t end = 0;
				arr.push(Json(basic_string(raw.substr(i), end)));
				i += end;
				continue;
			}
			if (c == ',' || std::isspace(static_cast<unsigned char>(c))) {
				++i;
				continue;
			}
			// a bare item (a number, a bool) up to the next comma / bracket
			size_t j = i;
			while (j < raw.size() && raw[j] != ',' && raw[j] != ']') ++j;
			arr.push(from_toml(raw.substr(i, j - i)));
			i = j;
		}
		return arr;
	}
	// a trailing comment
	if (const size_t hash = raw.find('#'); hash != std::string_view::npos) raw = trim(raw.substr(0, hash));
	if (raw == "true") return Json(true);
	if (raw == "false") return Json(false);
	const std::string s(raw);
	char* end = nullptr;
	const double v = std::strtod(s.c_str(), &end);
	if (end && !*end && !s.empty()) return Json(v);
	return Json(s);
}

std::string to_toml(const Json& value) {
	if (value.is_bool()) return toml_edit::boolean(value.as_bool());
	if (value.is_number()) return toml_edit::number(value.as_number());
	if (value.is_string()) return toml_edit::quote(value.as_string());
	if (value.is_array()) {
		std::string out = "[";
		for (size_t i = 0; i < value.size(); ++i) {
			if (i) out += ", ";
			out += to_toml(value[i]);
		}
		return out + "]";
	}
	if (value.is_null()) return "\"\"";
	return toml_edit::quote(value.dump()); // an object: kept as its JSON text
}

std::string toml_key(std::string_view key) {
	const bool bare = !key.empty() && std::all_of(key.begin(), key.end(), [](char c) {
		return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-';
	});
	return bare ? std::string(key) : toml_edit::quote(key);
}

std::string set_in_text(std::string text, const std::string& section, const std::string& key, const std::string& literal) {
	// an existing key is found by its name (quoted or not, its spelling kept); a new one is quoted when it must be
	const bool exists = toml_edit::keys(text).count(section + "." + key) > 0;
	return toml_edit::set(std::move(text), section, exists ? key : toml_key(key), literal);
}

} // namespace plugin_settings

void Settings::set_plugin_schemas(const std::string& id, const Json& schema, const std::string& name) {
	plugin_settings::Schema s;
	s.id = id;
	s.name = name;
	s.fields = plugin_settings::parse_fields(schema);
	plugin_settings::set(std::move(s));
}

void Settings::remove_plugin_schemas(const std::string& id) { plugin_settings::remove(id); }

// ---------------------------------------------------------------------------
//  Config's side: [plugins] and [plugins.<id>]
// ---------------------------------------------------------------------------

Json Config::plugin_settings(const std::string& id) const {
	const auto it = plugin_values.find(id);
	const Json stored = it == plugin_values.end() ? Json::object() : it->second;
	if (const ed::plugin_settings::Schema* s = ed::plugin_settings::find(id)) return ed::plugin_settings::effective(*s, stored);
	return stored;
}

namespace {
// section.key = literal written into the user's editor.toml (comments and other keys kept)
void write_user(const Config& config, const std::string& section, const std::string& key, const std::string& literal) {
	const fs::path path = Config::user_file();
	Config::write_default(config);
	std::string text;
	files::read(path, text);
	// a plugin's section the user wrote quoted ([plugins."acme.x"]) stays so
	std::string name = section;
	if (section.starts_with("plugins.")) {
		const std::string quoted = "plugins.\"" + section.substr(8) + "\"";
		if (text.find("[" + quoted + "]") != std::string::npos) name = quoted;
	}
	files::write(path, ed::plugin_settings::set_in_text(std::move(text), name, key, literal));
}
} // namespace

bool Config::set_plugin_setting(const std::string& id, const std::string& key, const Json& value, std::string* error) {
	auto fail = [&](std::string why) {
		if (error) *error = std::move(why);
		return false;
	};
	if (id.empty() || id.find_first_of("[]\"\n ") != std::string::npos) return fail("a bad plugin id");
	if (key.empty() || key.find_first_of("\"\n=") != std::string::npos) return fail("a bad setting name");
	Json v = value;
	if (const ed::plugin_settings::Schema* s = ed::plugin_settings::find(id)) {
		for (const ed::plugin_settings::Field& f : s->fields) {
			if (f.key != key) continue;
			v = ed::plugin_settings::coerce(f, value);
			if (!v.is_null()) continue;
			if (f.type != ed::plugin_settings::Type::Enum) return fail(key + " takes a " + std::string(ed::plugin_settings::type_key(f.type)));
			std::string options;
			for (const std::string& o : f.options) options += (options.empty() ? "" : ", ") + o;
			return fail(key + " is one of: " + options);
		}
	}
	if (v.is_null() || v.is_object()) return fail(key + ": a string, number, bool or list");
	Json& stored = plugin_values[id];
	if (!stored.is_object()) stored = Json::object();
	stored.set(key, v);
	const std::string section = "plugins." + id;
	write_user(*this, section, key, ed::plugin_settings::to_toml(v));
	if (on_written) on_written(section, key, v);
	return true;
}

bool Config::set_plugins_index(const std::string& url) {
	plugins_index = url.empty() ? std::string(kDefaultPluginsIndex) : url;
	write_user(*this, "plugins", "index", toml_edit::quote(plugins_index));
	if (on_written) on_written("plugins", "index", Json(plugins_index));
	return true;
}

} // namespace ed
