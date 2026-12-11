// A bot's persona on an engine: who it is when a session of it runs there. Claude Code gets the
// bot itself (`--agent <id>`); another engine either runs one of its OWN agents (a native one:
// Antigravity's .agents/agents/<name>.md with `agy acp --agent <name>`, OpenCode's agents as its
// ACP modes, Kiro's agents as its modes, Claude Code's agents with `--agent`) or gets the bot's
// definition CARRIED: its instructions, what it is for and its tools as the first part of the
// session's first prompt.
//
//   persona ""               Auto: the engine's own agent of the bot's name when it has one, else carried
//   persona "carry"          always carried
//   persona "native:<name>"  the engine's agent <name> (carried when the engine has none of that name)
//
// Pure code: files in, values out (unit tested in tests/unit_engines.cpp).
#pragma once

#include "team/teammate.hpp"

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace ed::team {

namespace fs = std::filesystem;

// one of an engine's own agents, as found in its files
struct NativeAgent {
	std::string engine;      // "agy"
	std::string name;        // "revisor": what the engine is told (agy --agent, the ACP mode)
	std::string description; // its first line
	std::string scope;       // "project", "global"
	fs::path file;
};

// the engines whose own agents a bot can run as (claude, agy, opencode, kiro)
bool has_native_agents(std::string_view engine);
// an engine's own agents (its files under `home` and the projects' roots), sorted by name; the
// ones Odin publishes for Kiro (odin-*) left out
std::vector<NativeAgent> native_agents(std::string_view engine, const fs::path& home, const std::vector<fs::path>& roots);

enum class PersonaKind { Auto, Carry, Native };
struct PersonaSetting {
	PersonaKind kind = PersonaKind::Auto;
	std::string native; // Native: the engine's agent
};
PersonaSetting parse_persona(std::string_view key);
std::string persona_key(const PersonaSetting& s);

// what a session of the bot on an engine gets
struct PersonaPlan {
	enum class Kind {
		Own,     // Claude Code: the bot itself (--agent <id>)
		Native,  // the engine's own agent `native`
		Carried, // its definition in the first prompt (`carried`)
	};
	Kind kind = Kind::Own;
	std::string native;  // Native: the engine's agent (Claude Code: --agent's value)
	std::string carried; // Carried: the text that goes before the first prompt
	std::string label;   // "persona: agy/revisor", "carried from Claude impl.md", "Claude Code agent revi"
	std::string note;    // why (Auto fell back, the chosen agent is gone...): "" none
};

// `prompt`: the bot's full instructions (an Odin bot's with its tone and notes; an agent file's body).
// `published`: Kiro has the agent Odin published for this bot (odin-<id>)
PersonaPlan plan_persona(const Teammate& t, std::string_view engine, const std::vector<NativeAgent>& natives, std::string_view prompt,
	bool published = false);

// the carried definition: who it is, what it is for, its instructions, its tools as the engine's words
std::string carried_definition(const Teammate& t, std::string_view prompt);
// Claude Code's tool names as what a bot may do on any engine: "read files, search files" (empty: none)
std::string tools_in_words(const std::vector<std::string>& tools);
// where the definition comes from: "Claude impl.md" (an agent file), "Odin's Revi" (an Odin bot)
std::string definition_source(const Teammate& t);

} // namespace ed::team
