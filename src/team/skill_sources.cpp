// Every skill Odin can read (skill_sources.hpp)
#include "team/skill_sources.hpp"

namespace ed::engine {

namespace {

// where tools keep skills in a home folder and in a project, besides what each engine's Setup reads
constexpr const char* kUserFolders[] = { ".agents/skills", ".gemini/skills", ".kiro/skills", ".config/opencode/skills", ".config/opencode/skill" };
constexpr const char* kProjectFolders[] = { ".odin/skills", ".agents/skills", ".agent/skills", ".codex/skills", ".gemini/skills", ".kiro/skills",
	".opencode/skills", ".opencode/skill" };

// a folder's name to be: nothing that leaves the skills folder it is copied into
bool plain_name(const std::string& s) {
	return !s.empty() && s != "." && s != ".." && s.find_first_of("/\\:*?\"<>|\n\r") == std::string::npos;
}

} // namespace

std::string bare_skill_name(const std::string& name) {
	const size_t colon = name.rfind(':');
	return colon == std::string::npos ? name : name.substr(colon + 1);
}

std::vector<SkillSource> read_skill_sources(const SkillReaders& readers, const SetupContext& ctx) {
	std::vector<SkillSource> out;
	std::set<std::string> seen;
	const auto add = [&](const std::vector<SetupItem>& items) {
		for (const SetupItem& s : items) {
			const std::string id = bare_skill_name(s.name);
			if (!plain_name(id) || s.file.empty() || is_published_copy(s.file) || !seen.insert(id).second) continue;
			const bool user = s.scope == "user" || s.scope == "global";
			out.push_back({ id, s.file, user ? "yours" : s.scope == "editor" ? "Odin" : s.scope, user || s.scope == "editor", s.description });
		}
	};
	for (const auto& [name, setup] : readers) add(setup->skills(ctx));
	for (const fs::path& root : ctx.roots)
		for (const char* folder : kProjectFolders) add(skills_in(root / folder, "project"));
	for (const char* folder : kUserFolders) add(skills_in(ctx.home / folder, "user"));
	return out;
}

std::set<std::string> present_on(const Setup& setup, const SetupContext& ctx) {
	std::set<std::string> out;
	if (!setup.caps().skills) return out;
	const bool claude = setup.id() == "claude";
	for (const SetupItem& s : setup.skills(ctx)) {
		// Claude Code's Setup lists Odin's own skills too: it has them only as team/session_skills gives them
		if (claude && (s.scope == "editor" || is_published_copy(s.file))) continue;
		out.insert(bare_skill_name(s.name));
	}
	// Codex reads the shared .agents/skills folders besides its own
	if (setup.id() == "codex") {
		for (const SetupItem& s : skills_in(ctx.home / ".agents" / "skills", "user")) out.insert(s.name);
		for (const fs::path& root : ctx.roots)
			for (const SetupItem& s : skills_in(root / ".agents" / "skills", "project")) out.insert(s.name);
	}
	return out;
}

} // namespace ed::engine
