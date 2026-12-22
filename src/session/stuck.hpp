// A session that says it works while its engine does nothing: the rules that tell it (pure: the
// view gathers the facts, tests give their own). What it can be:
//   ProcessGone    the engine process is no more (it died, or its end was never seen)
//   HiddenRequest  the engine asked for something (a permission, a question) that no card shows:
//                  it waits for an answer nobody can give
//   Silent         no word from the engine for a while: 3 min with no tool running, longer while a
//                  tool (a long Bash) or a subagent runs (it says nothing while it works)
// A request the user can see and answer is no stall: the session waits for them.
#pragma once

#include <cstddef>
#include <string>

namespace ed::session {

struct StuckFacts {
	bool turn = false;            // the session says it works (working / waiting / starting)
	bool process_running = false; // its process runs as far as the editor knows (its end not seen)
	bool process_alive = true;    // the system still has its pid (false: it is gone)
	bool asked = false;           // the engine asked something of the user (the activity's permission step)
	size_t pending_shown = 0;     // approvals / questions with a card waiting for an answer
	bool tool_running = false;    // a tool call of the turn has not returned
	bool agent_running = false;   // a subagent / background agent runs
	double now = 0.0;             // wall clock, seconds
	double last_event = 0.0;      // the last word from the engine (or the last message sent)
	double silent_seconds = 180;  // nothing running: stuck after this long (0: never)
	double busy_seconds = 600;    // a tool / an agent running: after this long (0: never)
};

enum class StuckKind { None, ProcessGone, HiddenRequest, Silent };

struct Stuck {
	StuckKind kind = StuckKind::None;
	double silent = 0.0; // seconds without a word
	std::string text;    // the banner's sentence ("" none)
	explicit operator bool() const { return kind != StuckKind::None; }
};

// a request no card shows: stuck once it is this old (its card may be a frame away)
inline constexpr double kHiddenRequestGrace = 8.0;

Stuck detect_stuck(const StuckFacts& facts);

// "45 s", "4 min", "1 h 05 min"
std::string stuck_duration(double seconds);

// the short word for lists (the AI SESSIONS row, WORKSPACES): "stuck?"
inline const char* stuck_word() { return "stuck?"; }

} // namespace ed::session
