// "Continue in another engine…": a session goes on in a new one, on another engine, in the
// same folder. The new session's composer gets a short handoff of the conversation (what was
// asked, where it got to, the files touched): drafted, never sent by itself, so
// the user reads and edits it first. Pure (unit tested in tests/unit_engines.cpp).
#pragma once

#include "claude/agent_protocol.hpp"

#include <string>
#include <vector>

namespace ed::claude {

struct HandoffInfo {
	std::string from_engine; // "Claude Code"
	std::string to_engine;   // "Codex"
	std::string title;       // the session's title ("" none)
	std::string cwd;         // its folder
	std::string session_id;  // the old session's id ("" not known)
	std::vector<std::string> files; // what it changed (relative paths); empty: its Edit / Write steps say
};

// at most `max_chars` (the composer is no place for a whole transcript): the first request, the
// latest requests and answers, the files, then what to do next
std::string handoff_summary(const std::vector<Block>& blocks, const HandoffInfo& info, size_t max_chars = 3500);

} // namespace ed::claude
