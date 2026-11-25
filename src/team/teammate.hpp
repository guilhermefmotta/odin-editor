// Teammates: Claude Code agents with a face. A teammate is an agent definition
// (Claude Code's Markdown with frontmatter: name, description, tools, model, then
// its instructions) plus what the editor adds: a mascot, its color, a tone, a role,
// and a notes file it keeps. The editor hands them to the Claude sessions it starts
// (claude --agents <file>), and a session can run as one of them (--agent maestro).
// Pure code: no Raven, no window (unit tested).
#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ed::team {

namespace fs = std::filesystem;

enum class Tone { Serious, Normal, Animated };
enum class Scope { BuiltIn, Personal, Project };

struct Teammate {
	std::string id;           // "revi": the agent's name for Claude Code
	std::string name;         // "Revi"
	std::string emoji;        // "🦊": how it signs
	std::string role;         // "revisor": a few words
	std::string description;  // what it is for: Claude reads it to decide when to delegate
	std::string instructions; // its system prompt (the Markdown body)
	std::vector<std::string> tools; // empty: every tool
	std::string model;        // "", "haiku", "sonnet", "opus"
	std::string mascot = "maestro"; // ui/icons/mascots/<mascot>.svg
	std::string color = "#a78bfa";  // its body color (any "#rrggbb")
	Tone tone = Tone::Animated;
	Scope scope = Scope::Personal;
	bool enabled = true;
	bool orchestrator = false; // Maestro: always there (customized, never deleted)
	fs::path file;             // where it is kept ("" built in)
};

std::string_view tone_key(Tone tone);
Tone tone_from(std::string_view key);
// how it talks: appended to its instructions
std::string tone_instruction(Tone tone);

// ---- Markdown with frontmatter (Claude Code's agent files) ----
// The editor's keys (mascot, color, tone, role, emoji, enabled, orchestrator) sit in the
// frontmatter too: Claude Code ignores keys it does not know.
std::string to_markdown(const Teammate& t);
std::optional<Teammate> parse_markdown(std::string_view text);

// The instructions a session gets: its own, its tone, how it signs, its notes.
std::string full_prompt(const Teammate& t, const fs::path& notes_file, std::string_view notes);

// ---- the team ----
// the ones that come with the editor (Maestro first)
std::vector<Teammate> builtin_team();
// `claude --agents` JSON: every enabled teammate except those a project defines itself
// (Claude Code reads <repo>/.claude/agents on its own); notes_of gives each one's notes file
std::string agents_json(const std::vector<Teammate>& team, const std::vector<std::pair<fs::path, std::string>>& notes);
// a Task / Agent call's subagent_type ("revi", "custom-editor-events:revi") -> the teammate
const Teammate* match_agent(const std::vector<Teammate>& team, std::string_view subagent_type);
// "Decision: …" / "Decisão: …" lines of a message
std::vector<std::string> decisions_in(std::string_view text);

// ---- best practices: what to fix in a definition ----
struct Lint {
	std::string message;
	bool serious = false;
};
std::vector<Lint> lint(const Teammate& t);

// ---- colors ----
struct Rgb {
	float r = 0, g = 0, b = 0;
};
std::optional<Rgb> parse_hex(std::string_view hex);
std::string to_hex(Rgb c);
// a shade of `c`: lightness moved by `dl` (-1..1, in HSL)
Rgb shade(Rgb c, float dl);
// a mascot's SVG in another color: its body color, the darker and the lighter one of the
// original drawing replaced by `color` and shades of it (accessories keep theirs)
std::string recolor_svg(std::string_view svg, std::string_view mascot, std::string_view color);
// the mascots there are (ids of ui/icons/mascots/*.svg) and each one's own body color
struct Mascot {
	const char* id;
	const char* body;  // its color as drawn
	const char* dark;  // ears, limbs
	const char* light; // belly
	const char* animal;
};
const std::vector<Mascot>& mascots();
const Mascot* mascot(std::string_view id);

// "Revi" -> "revi" (a Claude Code agent name: lower case, digits, dashes)
std::string make_id(std::string_view name);

} // namespace ed::team
