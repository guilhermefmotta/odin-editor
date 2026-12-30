// The skills of the open sessions: the Team's side (team.hpp; the logic in team/session_skills). Every session
// gets every skill, whatever engine it runs on, and hears of the ones that changed before its next turn.
#include "team/team.hpp"

#include "app/editor_app.hpp"
#include "core/files.hpp"
#include "engine/engine.hpp"
#include "engine/engine_setup.hpp"
#include "panels/claude_integration.hpp"
#include "session/agent_session.hpp"
#include "session/sessions.hpp"
#include "team/session_skills.hpp"
#include "team/skill_carry.hpp"

#include <algorithm>

namespace ed {

namespace {

// the skills of Odin's plugin in Claude Code ("" not installed)
fs::path plugin_skills() {
	if (!panels::load_integration_state().installed) return {};
	return panels::plugin_root() / panels::kPlugin / "skills";
}

bool lacks_skill_tool(const team::Teammate& t) {
	return !t.tools.empty() && std::find(t.tools.begin(), t.tools.end(), "Skill") == t.tools.end();
}

} // namespace

void Team::host_session_skills() {
	session::AgentSession::set_skill_host({ [this](const session::AgentSession& s) { return session_skill_dirs(s); },
		[this](const session::AgentSession& s, bool fresh, const std::string& message) { return session_skills_text(s, fresh, message); } });
}

std::vector<std::string> Team::session_skill_dirs(const session::AgentSession& s) {
	// the user's sessions and the bots' (not the assistant's, not a probe for an engine's models)
	if (s.engine_id() != "claude" || files::is_remote(s.cwd()) || !app_.sessions().find_record(s.key())) return {};
	const auto setup = engine::setup_of("claude");
	const engine::SessionSkills skills = engine::prepare_session_skills(*setup, engine::skill_readers(),
		engine::session_context(setup_context(), s.cwd(), s.add_dirs()), files::config_dir(), true, plugin_skills());
	std::vector<std::string> out;
	for (const fs::path& dir : skills.dirs) out.push_back(files::generic(dir));
	return out;
}

std::string Team::session_skills_text(const session::AgentSession& s, bool fresh, const std::string& message) {
	if (files::is_remote(s.cwd()) || !app_.sessions().find_record(s.key())) return {};
	const auto setup = engine::setup_of(s.engine_id());
	const engine::SessionSkills now = engine::prepare_session_skills(*setup, engine::skill_readers(),
		engine::session_context(setup_context(), s.cwd(), s.add_dirs()), files::config_dir(), false, plugin_skills());
	SkillsTold& told = skills_told_[s.key()];
	const bool first = fresh || told.engine != s.engine_id();
	std::string out;
	if (first) {
		// a bot's carried definition or its task has them already
		if (message.find("## Your skills\n") == std::string::npos) {
			const team::Teammate* bot = s.agent().empty() ? nullptr : find(s.agent());
			const bool claude = setup->id() == "claude";
			std::vector<std::string> used;
			if (bot && !bot->orchestrator && (!claude || lacks_skill_tool(*bot))) used = skills_used(*bot).names;
			// (Claude Code finds them all: only a bot of its own without the Skill tool needs the text)
			out = team::carried_skills(used, claude ? now.all : now.to_tell, !claude);
		}
	} else {
		out = engine::skills_changed_text(told.stamps, now);
	}
	const bool moved = !first && told.stamps != now.stamps;
	told = { s.engine_id(), now.stamps };
	if (moved) skills_changed(); // the roster, the lists, the other engines' copies
	return out;
}

} // namespace ed
