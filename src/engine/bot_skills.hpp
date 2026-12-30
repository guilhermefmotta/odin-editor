// The skills a bot uses, published to the engine it runs on (docs/plans/multitasking.md, M10 item 1).
//
// A bot moved from Claude Code to Codex still needs its house skills (review criteria, the domain's
// patterns). Odin copies each one it uses from where it is (Claude Code's ~/.claude/skills, a project's
// .claude/skills, a plugin's, Odin's own) into the engine's skills folder (engine::Setup::skills_folder:
// Codex $CODEX_HOME/skills, Antigravity ~/.gemini/config/skills), in the engine's format (a SKILL.md
// with `name` and `description` in its frontmatter). Each copy carries a `.odin-bot-skill` stamp: where it
// came from, the source's hash and the copy's own hash when written. So a later publish
//   - rewrites a copy whose source changed (the copy untouched since),
//   - never overwrites a copy the user edited since (it is reported "edited": the caller asks first),
//   - never touches a folder of that name that is not Odin's (the user's own skill: "available").
// Odin's own skills published with its integration (`.odin-skill`, skill_dirs.hpp) count as available.
// Every skill of the user's and Odin's own is published this way to every engine in use (Team::refresh_engine_skills), so a bot
// finds them wherever it runs. One publish at a time in the process (a run starts while the worker publishes).
// Blocking (files): small and bounded, fine on the UI thread for a handful of skills. Unit tested.
#pragma once

#include <filesystem>
#include <set>
#include <string>
#include <vector>

namespace ed::engine {

namespace fs = std::filesystem;

inline constexpr const char* kBotSkillMark = ".odin-bot-skill";

// a skill as found somewhere Odin reads (a folder with a SKILL.md)
struct SkillSource {
	std::string name;
	fs::path dir;
	std::string origin; // "yours", "project", "Odin", a plugin's name
	// the user's own or Odin's: may be copied into an engine's (global) skills folder. A project's or a
	// plugin's is not, it would show up in every other project: it goes with the work (team/skill_carry)
	bool shared = true;
	std::string description;
};

enum class SkillState {
	Available, // the engine has it: the user's own folder, Odin's integration copy, or an up-to-date copy
	Outdated,  // Odin's copy, its source changed since (the copy untouched): a publish rewrites it
	Edited,    // Odin's copy, changed by the user since it was written: overwritten only when asked
	Missing,   // not there; a source is known: a publish copies it
	Carried,   // not there and not to be copied (a project's, a plugin's; an engine with no skills folder): given with the work
	Unknown,   // not there, and Odin knows no source for it
};
const char* state_key(SkillState s);

struct BotSkill {
	std::string name;
	SkillState state = SkillState::Unknown;
	fs::path source, target;
};

struct BotSkillsStatus {
	fs::path dir;   // the engine's skills folder ("" it keeps none)
	std::vector<BotSkill> skills;
	size_t available() const;
	size_t publishable() const; // Missing + Outdated (+ Edited, asked)
	size_t edited() const;
};

// where each of `wanted` stands in `dir` (sources: where a missing one would come from, the first of a name wins;
// `present`: the names the engine already has somewhere else it reads, a project's or a plugin's: available)
BotSkillsStatus bot_skills_status(const std::vector<std::string>& wanted, const std::vector<SkillSource>& sources, const fs::path& dir,
	const std::set<std::string>& present = {});

struct BotSkillsPublish {
	bool ok = false;
	fs::path dir;
	std::vector<std::string> written, kept, edited /* left: the user's changes */, unknown /* no source */, carried /* given with the work */, foreign /* the user's own folder */;
	std::string error;
};
// copies the missing and outdated ones of `wanted` into `dir`; an edited copy only when its name is in
// `overwrite`. Idempotent.
BotSkillsPublish publish_bot_skills(const std::vector<std::string>& wanted, const std::vector<SkillSource>& sources, const fs::path& dir,
	const std::set<std::string>& overwrite = {}, const std::set<std::string>& present = {});

// a SKILL.md in the format every engine with skills folders reads: frontmatter with `name` and a
// `description` (the first paragraph of the body when it has none)
std::string engine_skill_md(const std::string& name, const std::string& text);

// a folder Odin wrote (its stamp or the integration's mark is there): a copy, never a source
bool is_published_copy(const fs::path& dir);
// Odin's unedited copies in `dir` whose source is gone (the skill was deleted) or is one of `sources` that is
// not shared (a project's, copied by an older Odin): removed. Their names
std::vector<std::string> prune_bot_skills(const fs::path& dir, const std::vector<SkillSource>& sources = {});

// the hash of a skill folder's files (the stamp excluded)
std::string skill_folder_hash(const fs::path& dir);

} // namespace ed::engine
