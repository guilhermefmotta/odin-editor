// Every skill Odin can read, wherever its file is: a skill belongs to Odin, the folder it was found in is only
// where the file lives. From here the skills are published to the engines (engine/bot_skills), given to a
// session (team/session_skills) or carried in words (team/skill_carry). The registry is read on the UI
// thread (skill_readers), the files anywhere.
#pragma once

#include "engine/bot_skills.hpp"
#include "engine/engine_setup.hpp"

#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace ed::engine {

using SkillReaders = std::vector<std::pair<std::string, std::shared_ptr<const Setup>>>; // its short name, the engine

// the registry's engines that have skills, Claude Code first (the house skills usually live there)
SkillReaders skill_readers();
// every skill, one per name (the first found wins: the readers' in their order, then the folders no reader knows, the
// user's ~/.agents/skills and the like, each project's .agents/skills, .codex/skills...). A plugin's "kit:lint" is
// "lint"; Odin's own copies are no sources. Shared: the user's and Odin's
std::vector<SkillSource> read_skill_sources(const SkillReaders& readers, const SetupContext& ctx);
// the skills an engine reads itself, wherever it does (a project's, a plugin's, its own folder)
std::set<std::string> present_on(const Setup& setup, const SetupContext& ctx);
// "kit:lint" -> "lint"
std::string bare_skill_name(const std::string& name);

} // namespace ed::engine
