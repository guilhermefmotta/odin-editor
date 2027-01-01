// editor.toml, the subset the editor reads. Same layout as the Odin editor's
// file, so one editor.toml serves both. Layers: defaults < user file <
// workspace file (<folder>/editor.toml).
#pragma once

#include "core/config_plugins.hpp"
#include "core/json.hpp"
#include "engine/engine_catalog.hpp"
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace ed {

namespace fs = std::filesystem;

enum class KeymapMode { Default, Vim, Emacs };

struct LspServerConfig {
	std::string id, name, command;
	std::vector<std::string> args, languages;
	bool enabled = true;
	int priority = 0;
};

// [[panels]]: a section of the sidebar drawn from a JSON file another program writes,
// and the command its actions run (+ <action id> <item id>)
struct PanelConfig {
	std::string id, title, source, shortcut;
	std::vector<std::string> action;
};

struct Config {
	int tab_size = 4;
	bool use_spaces = false;
	bool line_numbers = true;
	bool word_wrap = false;
	// on save: the language server formats the file, trailing spaces go, the file ends with a newline
	bool format_on_save = false;
	bool trim_trailing_whitespace = false;
	bool insert_final_newline = false;
	float ui_scale = 1.0f; // [ui] scale: the whole interface (Rset_ui_scale)
	int ui_transparency = 2; // [ui] transparency: what the sidebar and the bars let through, 0 subtle .. 4 clear (macOS)
	int zen_max_width = 100; // [zen] max_width: the text's width in columns in Zen mode
	float font_size = 14.0f;
	// [font] contrast: small text on 1x screens darkened and placed by thirds of a pixel (0 off, 1, up to 2)
	float text_contrast = 1.0f;
	float zoom = 1.0f;
	KeymapMode keymap = KeymapMode::Default;
	// "System" (the default): the light or the dark theme below, as the system's appearance asks
	std::string theme = "System";
	std::string theme_light = "CupertinoLight";
	std::string theme_dark = "MidnightCupertino";
	// "appearance = 2" in the file: its theme was chosen after the macOS-style default came; before it,
	// the ObsidianGlass the old default file wrote is read as "System"
	int appearance_version = 0;
	std::string ai_engine = "claude"; // [ai] engine: the engine new sessions run on (engine/engine.hpp)
	// [ai] bypass_permissions: start sessions on every engine in bypass mode and auto-approve tool
	// requests, background runs included: only questions reach the user (session/approval_rules, bypass_decision).
	// Not in the file: what the user set for Claude Code (inherit_bypass)
	bool ai_bypass_permissions = false;
	bool ai_bypass_set = false; // the file says it, on or off
	// [ai] enforce_scope: Odin's approver denies the file tools (Read, Grep, Glob, Edit...) of a session that
	// reach into a folder out of the workspace's search scope (workspace/scope_reach)
	bool ai_enforce_scope = true;
	// [ai] keep_awake: the computer does not go to sleep on its own while a session works (core/power)
	bool ai_keep_awake = true;
	// [ai] condense: Claude Code's, Codex's and Gemini CLI's shell commands go through Odin's output condenser (src/condense, their hooks)
	bool ai_condense = true;
	// [remote] control_master: ssh shares one connection per host (ControlMaster=auto, its socket in
	// <config>/remote/; not on Windows)
	bool remote_control_master = false;
	// [remote] the rest of Settings › Remote (docs/remote.md):
	//   ssh = "ssh"                     the ssh program ("" the default: ssh, Windows' System32\OpenSSH\ssh.exe)
	//   ssh_args = ["-o", "…"]           extra options given to every ssh
	//   server_dir = "~/.odin-server"   where the server is installed on a host
	//   auto_forward = true             a new host's ports are forwarded as programs open them
	//   keep_terminals_minutes = 30     a host keeps its terminals this long after the connection drops (0: off)
	//   devcontainer_cli = true         `devcontainer up` creates Dev Containers when that CLI is installed
	std::string remote_ssh;
	std::vector<std::string> remote_ssh_args;
	std::string remote_server_dir;
	bool remote_auto_forward = true;
	int remote_keep_terminals = 30;
	bool remote_devcontainer_cli = true;
	// [ai] stall_minutes: a session that works with no word from it for that long is said to be stalled (0: never)
	int ai_stall_minutes = 10;
	// [ai] auto_resume: a session stopped by a usage limit goes on by itself once the limit resets
	// (session/usage_limit); resume_message: what it is told then ("" the default)
	bool ai_auto_resume = true;
	std::string ai_resume_message;
	// [ai] busy_send: what Enter does with a message typed while the session works (session/fork):
	// "parallel" (a fork of the chat starts now), "steer" (into the turn at work: Claude Code), "queue"
	std::string ai_busy_send = "parallel";
	// [ai] lean / terse: the Lean and Terse modes' level for every session ("off", "lite", "full", "ultra";
	// modes/modes.hpp); a bot's own level and a session's (the composer's Send ▾) win
	std::string ai_lean = "off", ai_terse = "off";
	// [ai.engines.<id>]: a built-in engine changed (codex, gemini, opencode, kiro; claude: its model)
	// or an agent of the user's that speaks the Agent Client Protocol (engine/engine_catalog.hpp)
	struct AiEngine {
		std::string id, name, command, model;
		std::string permission_mode; // the mode new sessions on it start in ("" the engine's default)
		std::vector<std::string> args, env;
		bool has_args = false, has_env = false, has_client_fs = false, client_fs = false;
	};
	std::vector<AiEngine> ai_engines;
	// ai_engines as engine_catalog's overrides (resolve_profiles)
	std::vector<engine::EngineOverride> engine_overrides() const;
	std::string font_path;
	bool ligatures = true; // [font] ligatures: the OpenType contextual forms of the font (Fira Code -> != ===)
	int max_file_size_kb = 16 * 1024;
	int max_index_entries = 300000; // files and folders the workspace index keeps
	// [search] ripgrep: Search in Files and the bots' search tool run the bundled ripgrep when it is there
	// (features/ripgrep; else the built-in engine); respect_gitignore: rg leaves out what .gitignore /
	// .ignore files ignore (Settings > Files and search)
	bool search_ripgrep = true;
	bool search_respect_gitignore = true;
	// [graph] enabled: each local workspace's code graph is built in the background when it opens and
	// kept up to date on save (src/graph, docs/graph.md); max_files: the code files it reads at most
	bool graph_enabled = true;
	int graph_max_files = 200000;
	// [sessions] show_in_explorer (the older [claude] read too): the explorer's sessions group (the projects sessions work in)
	bool claude_show_in_explorer = true;
	// [review] base_branches: what a branch / worktree is compared with in the Changes of a
	// session (the newest merge-base wins); "origin/release/*" takes the highest version
	std::vector<std::string> review_base_branches = { "origin/master", "origin/main", "origin/develop",
		"origin/release/*", "origin/HEAD" };
	// [builds] patterns: the commands of Claude that are builds or tests ("go build|test", "mvn",
	// "gradlew"...: session/builds.hpp); empty: the built-in list
	std::vector<std::string> build_patterns;
	// [team] orchestrator: "auto" (the review of the user's setup decides), "claude-md" (Maestro
	// follows the user's own CLAUDE.md workflow), "maestro" (the editor's Maestro and its rules)
	std::string team_orchestrator = "auto";
	// [team] review_model: the model that reviews the user's setup once (a cheap one). Claude Code only
	// (the review runs on the default engine): another engine answers with its cheapest (engine_quick Tier::Cheap)
	std::string team_review_model = "haiku";
	// [flows] max_parallel: delegated teammates / flow steps running at once (docs/flows.md); more wait in a queue
	int flows_max_parallel = 3;
	// [agents] agent-to-agent messages and queues (docs/flows.md, "Agent messages & queues"): queued
	// tasks running at once per teammate, the hops of a message chain, messages / tasks per
	// conversation before the user is asked, per minute from one teammate, back-and-forth in a row
	int agents_queue_concurrency = 1;
	int agents_max_depth = 4;
	int agents_per_thread = 24;
	int agents_per_minute = 12;
	int agents_ping_pong = 10;
	// [agents] overlap: a bot about to edit a file another session is editing (workspace/claims):
	// "auto" (hold the bots' own runs, warn in the user's sessions), "warn", "ask", "hold", "off"
	std::string agents_overlap = "auto";
	// [agents] max_per_folder: bots at work at once in one folder (its repository), the user's sessions
	// counted; a delegation / flow step / queued task over it waits with its reason shown. 0: no limit
	int agents_max_per_folder = 3;
	// [agents] worktree: a fork / direct @bot run of a git folder in a git worktree of its own ("Run in a
	// worktree", flow/flow_worktree.cpp): "ask" (only when it names a file the chat is editing), "always", "never"
	std::string agents_worktree = "ask";
	// [agents] worktree_keep_days / worktree_keep_max: a discarded run's changes stay under
	// refs/odin/worktrees/<name> this many days, the newest this many per repository at most (an applied
	// run's ref goes once its changes are in the folder)
	int agents_worktree_keep_days = 30;
	int agents_worktree_keep_max = 20;
	// [agents] conflicts: two bots changed one file at the same time (workspace/conflict_resolver): "auto"
	// (Odin merges it, a resolver bot for the lines both changed; the user only reviews), "ask" (Compare
	// Writers is the user's). conflict_bot: the resolver bot when the workspace's Maestro session is not
	// running ("" maestro); conflict_timeout: seconds an attempt may take; conflict_fallback_bot: the bot of
	// the third attempt, after two of the resolver's were not accepted ("" the same bot on another
	// installed engine, when there is one); then the conflict is the user's
	std::string agents_conflicts = "auto";
	// [agents] fix_ci: a pipeline a session's push started failed: its failed jobs go back to that session, which
	// fixes them (at most 3 rounds a branch until it passes)
	bool agents_fix_ci = true;
	std::string agents_conflict_bot;
	std::string agents_conflict_fallback_bot;
	int agents_conflict_timeout = 600;
	// [routines] background: the routines run in a background service (`odin-editor --daemon`)
	// the editor starts, which goes on after the editor closes; false: in the editor while it is open
	bool routines_background = true;
	std::vector<LspServerConfig> lsp_servers;
	std::vector<PanelConfig> panels;
	// [sessions] integration_panel (the older [claude] read too): the Live Bots panel fed by the editor's
	// own sessions (every engine, every window) and Claude Code's Odin plugin hooks
	bool claude_integration_panel = true;
	// [sidebar] order / hidden / shown: the sidebar's panels, in the user's order, the ones hidden,
	// the ones off by default turned on (workspace/sidebar_layout.hpp; Settings › Sidebar)
	std::vector<std::string> sidebar_order, sidebar_hidden, sidebar_shown;
	// [plugins] index: where Plugins looks for plugins to install (docs/plans/plugins.md G2;
	// core/config_plugins.hpp kDefaultPluginsIndex)
	std::string plugins_index = kDefaultPluginsIndex;
	// [plugins.<id>]: each plugin's settings as written (the id keeps its dots: [plugins.acme.docker-tools]);
	// a later file's keys go over an earlier one's
	std::map<std::string, Json> plugin_values;
	// a plugin's settings: its manifest's defaults (when its schema is registered, core/config_plugins)
	// with the written values over them
	Json plugin_settings(const std::string& id) const;
	// sets [plugins.<id>] key = value (of the schema's type when it has one), written to the user's
	// editor.toml with core/toml_edit (comments and other keys kept); false with `error`
	bool set_plugin_setting(const std::string& id, const std::string& key, const Json& value, std::string* error = nullptr);
	// [plugins] index ("" the default)
	bool set_plugins_index(const std::string& url);
	// told after a setting is written through the two above (core/signals_sources: config_changed)
	static inline std::function<void(const std::string& section, const std::string& key, const Json& value)> on_written;

	void load_file(const fs::path& path); // lays the file over the current values
	// a workspace's own editor.toml, the same but for what only the user's own file says (a repository
	// must not): the bypass-permissions switch, the plugin index, the plugins' settings
	void load_workspace_file(const fs::path& path);
	// [ai] bypass_permissions not set by the user here: on when their own Claude Code settings start in bypass
	// (<claude_dir>/settings.json permissions.defaultMode). Never a project's settings: a repository cannot turn it on
	void inherit_bypass(const fs::path& claude_dir);
	void inherit_bypass(); // the user's own folder (CLAUDE_CONFIG_DIR, ~/.claude)
	static fs::path user_file();
	static bool write_default(const Config& config); // never overwrites; true when it wrote the file
};

} // namespace ed
