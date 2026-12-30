// Skills handed over in words: what a bot is given on an engine that keeps no skills folder (Kiro, OpenCode,
// an ACP agent of the user's), or for a skill that could not be copied into the engine's folder. The skills
// the bot uses go whole (their SKILL.md, bounded, with the folder their other files are in), the others as a
// list with the file to read when a task fits. Files in, text out (tests/unit_bot_run.cpp).
#pragma once

#include "engine/bot_skills.hpp"

#include <string>
#include <vector>

namespace ed::team {

struct CarryLimits {
	size_t each = 12 * 1024;  // a used skill's text
	size_t total = 48 * 1024; // all of them together; the ones past it are listed with their file
	size_t listed = 40;       // the others' lines
};
// `used`: the names of the skills the bot uses; `sources`: every skill Odin can read (the first of a name
// wins); `list_others`: also the skills it does not use, one line each. "" nothing to carry
std::string carried_skills(const std::vector<std::string>& used, const std::vector<engine::SkillSource>& sources, bool list_others,
	const CarryLimits& limits = {});

} // namespace ed::team
