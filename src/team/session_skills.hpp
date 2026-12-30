// The skills of one session, whatever engine it runs on. A skill is Odin's: each engine gets all of them the
// way it can take them.
//
//   Claude Code           what it does not find itself (another tool's folders, Odin's own) goes in a folder of
//                         Odin's, <config>/claude-skills/<the session's folders>/odin/.claude/skills, given with
//                         --add-dir: Claude Code loads the skills of an added folder and watches it for changes.
//                         Nothing is written into ~/.claude or a repository
//   Codex, Antigravity    the user's and Odin's copied into their skills folder (engine/bot_skills); a project's
//                         and a plugin's told, with the file to read
//   Kiro, OpenCode, ACP   all of them told
//
// `stamps` says what changed between two turns, so an open session hears of a new or edited skill with its next
// message. Files only, no registry: a worker, the UI thread or the daemon. tests/unit_engine_setup.cpp
#pragma once

#include "team/skill_sources.hpp"

#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace ed::engine {

using SkillStamps = std::map<std::string, std::string>; // a skill -> its folder, its files' times and sizes

struct SessionSkills {
	std::vector<SkillSource> all;     // every skill there is for this session
	std::vector<SkillSource> to_tell; // the ones its engine does not find itself
	std::vector<fs::path> dirs;       // Claude Code: the folders to start it with (--add-dir)
	SkillStamps stamps;
};

// `ctx` for a session in `cwd` (its repository) and `add_dirs`, instead of the workspace's folders
SetupContext session_context(SetupContext ctx, const fs::path& cwd, const std::vector<std::string>& add_dirs);
// Claude Code's folder for a session of `ctx` ("" no config folder)
fs::path claude_skills_dir(const SetupContext& ctx, const fs::path& config);
// Reads them and brings the engine's copies up to date. `starting`: its process is about to start (copies it no
// longer needs go too; while it runs only the ones whose source is gone). `plugin_skills`: the skills folder of
// Odin's plugin installed in Claude Code ("" not installed): the same skill there is not given twice
SessionSkills prepare_session_skills(const Setup& setup, const SkillReaders& readers, const SetupContext& ctx, const fs::path& config, bool starting,
	const fs::path& plugin_skills = {});

SkillStamps skill_stamps(const std::vector<SkillSource>& sources);
// what a session is told when they changed since its last turn ("" nothing did)
std::string skills_changed_text(const SkillStamps& before, const SessionSkills& now);

} // namespace ed::engine
