// Where a new skill (a SKILL.md the user writes: "Save last turn as skill") goes. A skill is Odin's, not an
// engine's, so there are two places:
//
//   This project   <project>/.claude/skills when the project keeps skills there, else <project>/.agents/skills
//                  (shared through git)
//   Everywhere     <config>/skills: Odin's own folder, every project
//
// Every engine gets both (team/session_skills). Saving one writes a NEW folder with its SKILL.md there (the
// user's action). Pure (unit tested in tests/unit_engine_setup.cpp).
//
// Odin's own skills reach an engine that reads a skills folder (Codex, Antigravity) as a copy
// (publish_odin_skills): each copied folder carries a `.odin-skill` mark, so a later publish rewrites only
// what changed, drops what Odin no longer has and never touches a skill of the user's. Claude Code's sessions
// are given them with --add-dir, its terminal with Odin's plugin.
#pragma once

#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace ed::engine {

namespace fs = std::filesystem;

struct SkillTarget {
	std::string id;    // "project", "editor"
	std::string label; // "This project", "Everywhere"
	std::string hint;  // what that means
	fs::path dir;      // the skills folder (a skill is <dir>/<name>/SKILL.md)
};

struct SkillTargetEnv {
	fs::path home;
	fs::path project;       // "" no project open: no project target
	fs::path editor_skills; // the editor's own skills folder ("" none)
	std::string codex_home; // $CODEX_HOME ("" ~/.codex)
};

// the skills folder of an engine ("" it has none); `project` for Claude Code's project folder
fs::path skills_dir(const std::string& engine, const SkillTargetEnv& env, bool project = false);
// every place a new skill can go: this project (when one is open), everywhere
std::vector<SkillTarget> skill_targets(const SkillTargetEnv& env);
// the targets ticked at first: everywhere when offered, else the first
std::vector<std::string> default_skill_targets(const std::vector<SkillTarget>& targets);

// ---- Odin's skills in the other engines' folders ----
// the file that marks a skill folder as Odin's copy
inline constexpr const char* kOdinSkillMark = ".odin-skill";
struct PublishResult {
	bool ok = false;          // the engine has a skills folder to publish into (and it was written)
	fs::path dir;             // that folder
	std::vector<std::string> written, kept, removed; // skills copied (new or changed), already the same, dropped
	std::vector<std::string> skipped; // a skill of the user's has that name: left alone
	std::string error;        // why not
};
// Odin's skills (env.editor_skills/<name>/SKILL.md and their text files) copied into `engine`'s skills
// folder (skills_dir): idempotent. Claude Code is not published to (its plugin carries them): ok false.
PublishResult publish_odin_skills(const std::string& engine, const SkillTargetEnv& env);
// Odin's marked copies removed from `engine`'s skills folder (its integration removed)
PublishResult unpublish_odin_skills(const std::string& engine, const SkillTargetEnv& env);
// the same for the running editor (its home, <config>/skills, $CODEX_HOME); nothing for an engine whose
// Setup keeps no skills folder (Kiro, OpenCode, a user's ACP agent). Blocking (files): a worker thread is better
PublishResult publish_odin_skills(const std::string& engine);
PublishResult unpublish_odin_skills(const std::string& engine);
// publish_odin_skills into every installed engine that keeps a skills folder (Claude Code excluded: its plugin
// carries them). Blocking: a worker thread. The engines written to, by id
std::vector<std::pair<std::string, PublishResult>> publish_odin_skills_everywhere();

} // namespace ed::engine
