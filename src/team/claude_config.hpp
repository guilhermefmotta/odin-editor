// What the user's Claude Code already has, read without changing anything: their agents
// (~/.claude/agents, each project's .claude/agents, the agents of the plugins they installed
// and enabled), their skills and their MCP servers. The editor shows those agents as
// teammates and writes Maestro's roster from all of it, so the user's own setup is what
// Maestro orchestrates. Pure code: files in, values out (unit tested).
#pragma once

#include "team/teammate.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace ed::team {

namespace fs = std::filesystem;

struct Skill {
	std::string name, description;
	std::string source; // "user", "project", a plugin's name
};

struct ClaudeSetup {
	std::vector<Teammate> agents; // Scope::User, Scope::Project, Scope::Plugin (ids "<plugin>:<name>")
	std::vector<Skill> skills;
	std::vector<std::string> mcp_servers; // names only ("railway", "sentry (plugin)")
};

// $CLAUDE_CONFIG_DIR, else ~/.claude
fs::path claude_dir(const fs::path& home);
// ~/.claude.json (or $CLAUDE_CONFIG_DIR/.claude.json)
fs::path claude_json(const fs::path& home);

// `own_plugin`: the editor's plugin, "<plugin>@<marketplace>" (its agents are the editor's teammates
// already; so are those of its plugin of before the rename, custom-editor-events)
ClaudeSetup discover(const fs::path& claude_dir, const fs::path& claude_json, const std::vector<fs::path>& project_roots,
	std::string_view own_plugin = "odin@odin");

// A face for an agent the editor did not make: its mascot and color picked from its name,
// distinct from the faces already taken when there is a free one.
struct Look {
	std::string mascot, color;
};
Look assign_look(std::string_view id, const std::vector<Look>& taken);

// Maestro's roster, appended to its prompt: every enabled agent but Maestro with what it is
// for, grouped by where it comes from, the user's skills and MCP servers. `prefix` names the
// editor's own agents ("" in the editor's sessions; "odin:" in its plugin).
// Bounded: long descriptions are cut, very long lists end with "and N more".
std::string maestro_section(const std::vector<Teammate>& roster, const std::vector<Skill>& skills,
	const std::vector<std::string>& mcp_servers, std::string_view prefix = {});
// how Maestro delegates across engines (the `delegate` / `run_flow` tools of the editor), with the
// teammates that run on another engine; part of maestro_section
std::string delegation_section(const std::vector<Teammate>& roster, std::string_view prefix = {});

} // namespace ed::team
