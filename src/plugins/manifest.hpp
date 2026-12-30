// A plugin's manifest, odin-plugin.toml at its package's root (docs/plans/plugins.md, G1): who it is
// (id, name, version, publisher), the plugin API it needs (`odin = "^1"`), its code (`main`, run by
// the plugin host, P3), the permissions it asks for, its activation events, what it adds as data
// ([contributes]: themes, snippets, keybindings, LSP / DAP servers, ACP engines, bots, skills, flows,
// routines, run targets, MCP servers, commands) and its settings' schema ([settings]).
//
// Pure: no window, no files but the glob expansion (unit tested in tests/unit_plugins.cpp). The TOML
// reader here is a small one (tables, arrays of tables, dotted and quoted keys, inline tables, arrays
// over several lines, the four string forms, numbers, booleans): what a manifest is written with.
#pragma once

#include "core/json.hpp"

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ed::plugins {

namespace fs = std::filesystem;

inline constexpr const char* kManifestFile = "odin-plugin.toml";
inline constexpr const char* kPackageExtension = ".odinplugin";
// the plugin API this editor implements: a manifest's `odin` range must allow it
inline constexpr const char* kApiVersion = "1.0.0";

// ---- TOML ----
// the document as a JSON object (dates are kept as strings); nullopt and `error` ("line 4: ...")
// when it cannot be read
std::optional<Json> parse_toml(std::string_view text, std::string* error = nullptr);

// ---- versions (semver) ----
struct Version {
	int major = 0, minor = 0, patch = 0;
	std::string pre; // "beta.1" ("" a release)
};
std::optional<Version> parse_version(std::string_view text);
int compare(const Version& a, const Version& b); // <0, 0, >0 (a pre-release before its release)
std::string to_string(const Version& v);
// "^1", "^1.2", "~1.2.3", ">=1.0 <2", "1.x", "1", "*", "=1.2.3", "1.2.3" (exact); "a || b" either
bool satisfies(const Version& v, std::string_view range);
bool valid_range(std::string_view range);

// ---- names ----
// "acme.docker-tools": publisher.name, each part [a-z0-9-], starting with a letter or digit
bool valid_id(std::string_view id);
// fs:workspace, fs:any, process:spawn, network:<host>, ai:sessions, commands, secrets, native
bool known_permission(std::string_view permission);
// what the user is asked to allow ("Read and change the files of your workspace")
std::string permission_label(std::string_view permission);
// onStartup, onCommand:<id>, onLanguage:<id>, onEvent:<kind>, workspaceContains:<glob>
bool known_activation(std::string_view event);
// a relative path inside the package: no "..", not absolute, no drive, no backslash
bool safe_relative(std::string_view path);

// ---- the manifest ----
struct SnippetFile {
	std::string language; // VS Code's language id ("go", "cpp"; "" every language)
	std::string path;
};
struct Keybinding {
	std::string command, keys; // keys as the command registry writes them ("Mod+Alt+U")
};
struct LanguageDecl { // editor/language_files reads its files
	std::string id;
	std::vector<std::string> extensions, filenames;
	std::string grammar;       // a grammar TOML (G3b)
	std::string configuration; // a VS Code language-configuration.json, for what the grammar leaves out
};
struct LspServer {
	std::string id, name, command;
	std::vector<std::string> args, languages;
};
struct DapAdapter {
	std::string type, command;
	std::vector<std::string> args, languages;
};
struct AcpEngine {
	std::string id, name, command;
	std::vector<std::string> args, env; // env: NAME=value
};
struct RunTarget {
	std::string name, command, cwd; // cwd may say ${workspace}
	std::vector<std::string> env;   // NAME=value
};
struct McpServer {
	std::string name, command;
	std::vector<std::string> args, env; // env: NAME=value
};
struct CommandDecl {
	std::string id, title;
	std::string when; // "" always; "workspaceContains:<glob>"
};
struct Setting {
	std::string key;         // "compose.file"
	std::string type;        // string, number, integer, boolean, array
	Json default_value;      // null when not given
	std::string description;
	std::vector<std::string> choices; // `enum`
};

struct Contributes {
	std::vector<std::string> themes;   // globs: Odin theme XML or VS Code theme JSON
	std::vector<SnippetFile> snippets; // VS Code snippet files
	std::vector<Keybinding> keybindings;
	std::vector<LanguageDecl> languages;
	std::vector<LspServer> lsp;
	std::vector<DapAdapter> dap;
	std::vector<AcpEngine> engines;
	std::vector<std::string> bots;     // globs: teammate Markdown
	std::vector<std::string> skills;   // globs: skill folders (a SKILL.md inside)
	std::vector<std::string> flows;    // globs: flow YAML
	std::string routines;              // a routines.toml
	std::vector<RunTarget> run;
	std::vector<McpServer> mcp;
	std::vector<CommandDecl> commands;
	bool empty() const;
};

struct Manifest {
	std::string id, name, version, description, publisher, license, odin = "^1", main;
	std::string icon, repository;
	std::vector<std::pair<std::string, std::string>> native; // platform -> executable (plugins/native_plugin); not used with `main`
	std::vector<std::string> permissions, activation;
	Contributes contributes;
	std::vector<Setting> settings;
	bool has_code() const { return !main.empty() || !native.empty(); }
	const Setting* setting(std::string_view key) const;
};

struct ParseResult {
	std::optional<Manifest> manifest; // nullopt when an error was found
	std::vector<std::string> errors, warnings;
	bool ok() const { return manifest.has_value(); }
};
// odin-plugin.toml -> the manifest, checked (ids, versions, the API range, paths, permissions)
ParseResult parse_manifest(std::string_view toml);

// what it adds, one line each ("2 themes: themes/*.xml", "LSP server docker-ls (dockerfile)")
std::vector<std::string> describe_contributions(const Manifest& m);
// the permissions it asks for that `granted` lacks (an update asking for more needs a new approval)
std::vector<std::string> new_permissions(const std::vector<std::string>& requested, const std::vector<std::string>& granted);

// ---- files of the package ----
// '*' (no '/') and '?' in a name
bool glob_match(std::string_view pattern, std::string_view name);
// the files (or, with `dirs`, folders) of `root` a pattern names ("themes/*.xml", "skills/*",
// "routines.toml"): wildcards in the last part only; an unsafe pattern names nothing. Sorted.
std::vector<fs::path> expand(const fs::path& root, std::string_view pattern, bool dirs = false);

// ---- activation ----
// the plugin starts on this event: "onStartup", "onCommand:<id>", "onLanguage:<id>", "onEvent:<kind>",
// "workspaceContains" (any of its globs found by `contains`); "*" in the manifest is every event
bool activates_on(const Manifest& m, std::string_view event, const std::function<bool(std::string_view glob)>& contains = {});
// a command's `when`: "" true; "workspaceContains:<glob>" asks `contains`; anything else true
bool when_holds(std::string_view when, const std::function<bool(std::string_view glob)>& contains);

// ---- a project's recommendations (<root>/.odin/plugins.toml: recommended = ["id", ...]) ----
std::vector<std::string> parse_recommendations(std::string_view toml);

} // namespace ed::plugins
