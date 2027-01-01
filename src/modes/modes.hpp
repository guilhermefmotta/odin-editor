// Lean and Terse: two built-in behaviors any session can have, on every engine (docs/features.md, "Lean and
// Terse modes"). Lean asks for the smallest complete change; Terse for short replies that keep their whole
// technical substance. Each has a level, set in Settings › AI ([ai] lean / terse), per bot (its definition's
// `lean:` / `terse:`) and per session (the composer's Send ▾), resolved in that order: session > bot > [ai].
// The text goes in the context Odin already gives each session (session/agent_session: Claude Code's system
// prompt, an ACP agent's first message), never into the user's files.
// Ideas from ponytail (MIT) and caveman's skills (MIT), re-written for Odin: docs/licenses.md.
// Pure code: no Raven, no window (tests/unit_modes.cpp).
#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace ed::modes {

enum class Mode { Lean, Terse };
enum class Level { Off, Lite, Full, Ultra };

// "off", "lite", "full", "ultra"
std::string_view level_key(Level level);
// the key back (case and spaces ignored); nullopt for anything else ("" too: not set)
std::optional<Level> parse_level(std::string_view text);
// "Lean", "Terse"
std::string_view mode_name(Mode mode);
// "Off", "Lite", "Full", "Ultra"
std::string_view level_label(Level level);

// What the engine is told for the mode at that level; "" for Off
std::string mode_text(Mode mode, Level level);

struct ModeSettings {
	Level lean = Level::Off, terse = Level::Off;
	bool any() const { return lean != Level::Off || terse != Level::Off; }
	Level of(Mode mode) const { return mode == Mode::Lean ? lean : terse; }
	bool operator==(const ModeSettings&) const = default;
};

// One layer's choice, as a session record, a bot's definition or the config keep it ("" not set there:
// the next layer decides; an unknown word counts as not set)
struct ModeChoice {
	std::string_view lean, terse;
};
// session > bot > config; not set anywhere: Off
ModeSettings resolve(ModeChoice session, ModeChoice bot, ModeChoice config);

// Both modes' text in one block for the engine's context ("" when both are Off)
std::string instructions(const ModeSettings& settings);
// What the next message says when the modes changed after the engine was given them: `modes` (instructions():
// the new block, which replaces the one given earlier; "" both are off now)
std::string changed_note(std::string_view modes);

// ---- the context each engine family gets ----
enum class Family { Claude, Acp };
struct EngineContext {
	std::string system_prompt; // Claude Code: --append-system-prompt (every call of its process)
	std::string first_message; // an ACP agent (Codex, Antigravity, Kiro, OpenCode...): before its first prompt
};
// A session's context at the start of an engine session: `base` (Odin's instructions for it, the workspace
// map; "" none) and `modes` (instructions(): "" none)
EngineContext engine_context(Family family, std::string_view base, std::string_view modes);

} // namespace ed::modes
