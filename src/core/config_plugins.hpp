// Plugin settings (docs/plans/plugins.md G4): what a plugin's manifest declares in [settings], and the
// values the user set, kept as [plugins.<id>] in the user's editor.toml (core/config.hpp:
// Config::plugin_settings, Config::set_plugin_setting). Settings › Plugins draws a page of them
// (app/settings_plugins.cpp).
//
// A schema is the manifest's [settings] table as JSON, its keys in order:
//   { "compose.file": { "type": "string", "default": "docker-compose.yml", "description": "…" },
//     "verbose":      { "type": "bool", "default": false },
//     "port":         { "type": "number", "default": 8080, "minimum": 1, "maximum": 65535 },
//     "mode":         { "type": "enum", "values": ["fast", "safe"], "default": "safe" } }
// Types: string, number (integer too), bool (boolean), enum (values / enum: its options; a string
// with an enum list is one too), array (list: of strings and numbers, typed separated by commas). Unknown types are read as string.
//
// The plugin manager (P1) registers a plugin's schema when it is installed / enabled and removes it
// when it goes: Settings::set_plugin_schemas / remove_plugin_schemas.
//
// Pure code (no Raven): unit-tested (tests/unit_contrib.cpp).
#pragma once

#include "core/json.hpp"

#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace ed {

namespace plugin_settings {

enum class Type { String, Number, Bool, Enum, List };
const char* type_key(Type type); // "string", "number", "bool", "enum", "list"

struct Field {
	std::string key;          // "compose.file"
	Type type = Type::String;
	std::string title;        // "Compose file" ("" : the key)
	std::string description;
	Json default_value;       // null: none
	std::vector<std::string> options; // Enum
	bool has_min = false, has_max = false;
	double min = 0, max = 0;
	bool integer = false;     // number: "integer" type, or integral bounds and default
};

struct Schema {
	std::string id;   // "acme.docker-tools"
	std::string name; // "Docker Tools" ("" : the id)
	std::vector<Field> fields;
};

// the manifest's [settings] as JSON -> its fields, in order; `warnings`: fields left out / read loosely
std::vector<Field> parse_fields(const Json& settings, std::string* warnings = nullptr);
// a value as the field wants it (a string for a number field read as one...); nullopt-like null when it
// cannot be one
Json coerce(const Field& field, const Json& value);
// the field's defaults with `stored` over them (values of keys no field has are kept as they are)
Json effective(const Schema& schema, const Json& stored);

// the registered schemas (UI thread)
void set(Schema schema);
bool remove(std::string_view id);
const std::vector<Schema>& all();
const Schema* find(std::string_view id);
int subscribe(std::function<void()> listener);
void unsubscribe(int id);

// TOML <-> JSON for the values of [plugins.<id>]: "\"text\"" -> "text", true, 14.5, ["a", "b"]
Json from_toml(std::string_view raw);
std::string to_toml(const Json& value);
// a key as written in TOML: bare when it can be ("port"), quoted otherwise ("\"compose.file\"")
std::string toml_key(std::string_view key);
// an editor.toml's text with section.key = literal (core/toml_edit: comments and other keys kept)
std::string set_in_text(std::string text, const std::string& section, const std::string& key, const std::string& literal);

} // namespace plugin_settings

// The API the plugin manager (P1) calls
struct Settings {
	// a plugin's [settings] schema (the manifest's table as JSON); `name`: its display name
	static void set_plugin_schemas(const std::string& id, const Json& schema, const std::string& name = {});
	static void remove_plugin_schemas(const std::string& id);
};

// the default plugin index ([plugins] index, docs/plans/plugins.md G2)
inline constexpr const char* kDefaultPluginsIndex = "https://raw.githubusercontent.com/odin-editor/plugins-index/main/index.json";

} // namespace ed
