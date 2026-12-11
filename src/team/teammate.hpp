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
// BuiltIn / Personal: the editor's own; Project / User / Plugin: agents Claude Code already has
// (<repo>/.claude/agents, ~/.claude/agents, an installed plugin's agents/): listed, never rewritten
// unless the user confirms an edit (a plugin's never)
enum class Scope { BuiltIn, Personal, Project, User, Plugin };

struct Teammate {
	std::string id;           // "revi": the agent's name for Claude Code
	std::string name;         // "Revi"
	std::string emoji;        // "🦊": how it signs
	std::string role;         // "revisor": a few words
	std::string description;  // what it is for: Claude reads it to decide when to delegate
	std::string instructions; // its system prompt (the Markdown body)
	std::vector<std::string> tools; // empty: every tool
	std::string model;        // "", "haiku", "sonnet", "opus"
	// the engine a session started as this teammate runs on ("" the session's / the default one):
	// "codex", "gemini"... (frontmatter `engine:`, an editor key). A teammate Claude Code delegates
	// to inside a session (the Agent tool) still runs in that session's engine.
	std::string engine;
	// who it is on an engine other than Claude Code (team/persona.hpp): "" auto (the engine's own agent of
	// its name, else its definition carried), "carry", "native:<the engine's agent>" (frontmatter `persona:`)
	std::string persona;
	std::string mascot = "maestro"; // ui/icons/mascots/<mascot>.svg
	std::string color = "#a78bfa";  // its body color (any "#rrggbb")
	Tone tone = Tone::Animated;
	Scope scope = Scope::Personal;
	bool enabled = true;
	bool orchestrator = false; // Maestro: always there (customized, never deleted)
	fs::path file;             // where it is kept ("" built in)
	std::string plugin;        // Scope::Plugin: the plugin it comes with (its id is "<plugin>:<name>")
};

std::string_view tone_key(Tone tone);
Tone tone_from(std::string_view key);
// how it talks: appended to its instructions
std::string tone_instruction(Tone tone);

// ---- Markdown with frontmatter (Claude Code's agent files) ----
// The editor's keys (mascot, color, tone, role, emoji, enabled, orchestrator) sit in the
// frontmatter too: Claude Code ignores keys it does not know.
// editor_keys false: a plain Claude Code agent file (the user's own agents keep their format)
std::string to_markdown(const Teammate& t, bool editor_keys = true);
std::optional<Teammate> parse_markdown(std::string_view text);

// The instructions a session gets: its own, its tone, how it signs, its notes.
std::string full_prompt(const Teammate& t, const fs::path& notes_file, std::string_view notes);

// ---- the team ----
// the ones that come with the editor (Maestro first)
std::vector<Teammate> builtin_team();
// `claude --agents` JSON: every enabled teammate except those a project defines itself
// (Claude Code reads <repo>/.claude/agents on its own); notes_of gives each one's notes file
// Only the editor's own (built-in, personal) go in it: Claude Code loads the project's, the user's and the plugins'
// agents itself; an editor teammate whose name one of those uses is left out (the user's wins). Maestro's prompt
// gets `maestro_extra` (its roster: claude_config's maestro_section).
std::string agents_json(const std::vector<Teammate>& team, const std::vector<std::pair<fs::path, std::string>>& notes,
	std::string_view maestro_extra = {});
// the editor's own teammate (built-in or personal)
inline bool editor_own(const Teammate& t) { return t.scope == Scope::BuiltIn || t.scope == Scope::Personal; }
// a Task / Agent call's subagent_type ("revi", "odin:revi") -> the teammate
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

// the engine · model chip of a teammate (the Team window's cards, "Now, in the session in front"):
// "Claude Code · haiku", "Antigravity · gemini-3-flash", "Codex · default model"
std::string engine_model_badge(std::string_view engine_name, std::string_view model);

} // namespace ed::team
