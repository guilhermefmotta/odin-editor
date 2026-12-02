// What Kiro (kiro.dev, `kiro-cli`) keeps, read without changing anything, and the agent files
// the editor publishes for it. Pure code: files in, values out (unit tested).
//
//   ~/.kiro/agents/*.json|*.md        the user's agents (global); <project>/.kiro/agents too
//   ~/.kiro/settings/mcp.json         MCP servers (global); <project>/.kiro/settings/mcp.json
//   ~/.kiro/steering/*.md             instructions for every workspace; <project>/.kiro/steering
//   <project>/.kiro/specs/<name>/     a spec: requirements.md (or bugfix.md), design.md, tasks.md
//
// The editor's teammates for Kiro are agent files named odin-<id>.json in ~/.kiro/agents (Kiro
// finds agents there and in a project's .kiro/agents only); the editor writes and removes those
// files and never touches any other. Before the rename to Odin they were custom-editor-<id>.json:
// publishing again removes the old file of each teammate it writes.
#pragma once

#include "core/json.hpp"
#include "team/teammate.hpp"

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace ed::engine::kiro {

namespace fs = std::filesystem;

inline constexpr std::string_view kAgentPrefix = "odin-";
inline constexpr std::string_view kLegacyAgentPrefix = "custom-editor-";
// a file name of the editor's own agents (either prefix)
bool own_agent_file(std::string_view file_name);

// $KIRO_HOME, else ~/.kiro
fs::path kiro_dir(const fs::path& home);

// ---- agents ----
// one agent file (.json, or .md with frontmatter): nullopt when it is not one
std::optional<team::Teammate> parse_agent(const fs::path& file, std::string_view text);
// the user's and the projects' agents (the editor's own published ones left out)
std::vector<team::Teammate> agents(const fs::path& kiro_dir, const std::vector<fs::path>& project_roots);

// ---- MCP servers ----
struct McpEntry {
	std::string name, scope; // scope: "kiro" (global), "kiro project"
	std::string transport;   // "stdio", "http"
	std::string target;      // "npx -y x", "https://..."
	fs::path source, project;
	bool disabled = false;
	std::vector<std::string> env_keys;
};
std::vector<McpEntry> mcp_servers(const fs::path& kiro_dir, const std::vector<fs::path>& project_roots);

// ---- steering ----
struct Steering {
	std::string name, scope; // "global", "project"
	fs::path file;
	std::string inclusion;   // frontmatter `inclusion` (always, fileMatch, manual), "" always
};
std::vector<Steering> steering(const fs::path& kiro_dir, const std::vector<fs::path>& project_roots);

// ---- specs ----
struct SpecTask {
	std::string id;    // "1", "2.1" (as numbered), else its position
	std::string text;  // the first line, without the checkbox and the number
	std::string details; // the lines under it (indented bullets)
	bool done = false, optional = false, in_progress = false;
	int depth = 0;
	int line = 0;      // 1-based, in tasks.md
};
struct Spec {
	std::string name;
	fs::path dir, project;
	fs::path requirements, design, tasks; // empty when missing (bugfix.md counts as requirements)
	std::vector<SpecTask> task_list;
	int done = 0, total = 0;
};
std::vector<SpecTask> parse_tasks(std::string_view tasks_md);
std::vector<Spec> specs(const std::vector<fs::path>& project_roots);
// what the composer gets for "Run task with agent"
std::string task_prompt(const Spec& spec, const SpecTask& task);

// ---- the editor's teammates as Kiro agents ----
// `prompt`: the teammate's full instructions (tone, notes and, for Maestro, its roster)
Json agent_json(const team::Teammate& t, std::string_view prompt);
std::string agent_file_name(std::string_view id);        // "odin-revi.json"
std::string legacy_agent_file_name(std::string_view id); // "custom-editor-revi.json"
// Maestro's roster for Kiro: who to hand work to (Kiro's subagent tool), by agent name
std::string maestro_kiro_section(const std::vector<team::Teammate>& editor_team, const std::vector<team::Teammate>& user_agents);

} // namespace ed::engine::kiro
