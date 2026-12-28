// Bots that move between engines: the Team's side (team.hpp; the logic in team/bot_move and
// engine/bot_skills). Skills published to the engine a bot runs on, the redirects of Claude Code's own
// sub-agent calls, the workflow files kept in step with the bots' engines, the test runs.
#include "team/team.hpp"

#include "core/files.hpp"
#include "core/json.hpp"
#include "engine/engine.hpp"
#include "engine/engine_setup.hpp"
#include "panels/claude_integration.hpp"

#include <algorithm>
#include <format>

namespace ed {

namespace {

fs::path test_runs_file(const std::string& id) {
	std::string safe;
	for (char c : id) safe += (c == ':' || c == '/' || c == '\\') ? '_' : c;
	return files::config_dir() / "teammates" / "test-runs" / (safe + ".json");
}

std::vector<std::pair<std::string, std::string>> engine_names() {
	std::vector<std::pair<std::string, std::string>> out;
	engine::Registry& r = engine::Registry::get();
	for (const auto& e : r.all()) out.emplace_back(e->id(), r.short_name(e->id()));
	return out;
}

} // namespace

const std::vector<engine::SkillSource>& Team::skill_sources(bool refresh) const {
	if (skill_sources_read_ && !refresh) return skill_sources_;
	skill_sources_.clear();
	const engine::SetupContext ctx = setup_context();
	// Claude Code first (the house skills usually live there), then the registry's order
	std::vector<std::string> ids = { "claude" };
	for (const auto& e : engine::Registry::get().all())
		if (e->id() != "claude") ids.push_back(e->id());
	for (const std::string& id : ids) {
		const auto setup = engine::setup_of(id);
		if (!setup->caps().skills) continue;
		const std::string name = engine::Registry::get().short_name(id);
		for (const engine::SetupItem& s : setup->skills(ctx)) {
			// a plugin's "kit:lint" is published as "lint"
			const std::string bare = s.name.substr(s.name.rfind(':') == std::string::npos ? 0 : s.name.rfind(':') + 1);
			if (bare.empty() || s.file.empty()) continue;
			skill_sources_.push_back({ bare, s.file, name + " \xC2\xB7 " + s.scope });
		}
	}
	skill_sources_read_ = true;
	return skill_sources_;
}

team::SkillUse Team::skills_used(const team::Teammate& t) const {
	std::vector<std::string> known;
	for (const engine::SkillSource& s : skill_sources()) known.push_back(s.name);
	for (const team::EngineSkills& e : engine_skills_)
		for (const team::Skill& s : e.skills) known.push_back(s.name);
	std::sort(known.begin(), known.end());
	known.erase(std::unique(known.begin(), known.end()), known.end());
	return team::skills_used(t, known);
}

namespace {
// the skills an engine already has wherever it reads them (a project's, a plugin's, its own folder)
std::set<std::string> present_on(const engine::Setup& setup, const engine::SetupContext& ctx) {
	std::set<std::string> out;
	if (!setup.caps().skills) return out;
	for (const engine::SetupItem& s : setup.skills(ctx)) out.insert(s.name.substr(s.name.rfind(':') == std::string::npos ? 0 : s.name.rfind(':') + 1));
	return out;
}
} // namespace

engine::BotSkillsStatus Team::bot_skills(const team::Teammate& t, const std::string& engine) const {
	const std::string id = skills_engine(t, engine);
	const auto setup = engine::setup_of(id);
	const engine::SetupContext ctx = setup_context();
	return engine::bot_skills_status(skills_used(t).names, skill_sources(), setup->skills_folder(ctx), present_on(*setup, ctx));
}

engine::BotSkillsPublish Team::publish_bot_skills(const team::Teammate& t, const std::string& engine, const std::set<std::string>& overwrite) {
	const std::string id = skills_engine(t, engine);
	const auto setup = engine::setup_of(id);
	const engine::SetupContext ctx = setup_context();
	engine::BotSkillsPublish r = engine::publish_bot_skills(skills_used(t).names, skill_sources(true), setup->skills_folder(ctx), overwrite, present_on(*setup, ctx));
	if (!r.written.empty()) {
		skill_sources(true);
		refresh_engine_skills(); // its card's "skills: N of M" and the handoffs see them
	}
	return r;
}

std::vector<team::Redirect> Team::redirects() const { return team::redirects_for(members_, engine_names()); }

void Team::write_redirects() {
	const std::string text = team::redirects_json(redirects());
	if (text == redirects_written_) return;
	std::error_code ec;
	fs::create_directories(panels::bot_redirects_file().parent_path(), ec);
	if (files::write(panels::bot_redirects_file(), text)) redirects_written_ = text;
}

std::vector<std::string> Team::redirect_warnings(const team::Teammate& t) const {
	std::vector<std::string> out;
	if (t.orchestrator || t.engine.empty()) return out;
	engine::Registry& reg = engine::Registry::get();
	const std::string assigned = reg.engine(t.engine).id();
	const std::string assigned_name = reg.short_name(assigned);
	const engine::SetupContext ctx = setup_context();
	std::vector<team::NativeCaller> callers;
	for (const auto& e : reg.all()) {
		const auto setup = engine::setup_of(e->id());
		if (!setup->profile().native_subagents || e->id() == "claude" || !setup->caps().agents) continue;
		team::NativeCaller c;
		c.engine = e->id();
		c.engine_name = reg.short_name(e->id());
		for (const team::NativeAgent& a : setup->native_agents(ctx)) c.agents.push_back(a.name);
		callers.push_back(std::move(c));
	}
	out = team::native_call_warnings(t, assigned, assigned_name, callers);
	if (assigned != "claude") {
		const panels::IntegrationState st = panels::load_integration_state();
		if (!st.installed || panels::integration_outdated(st))
			out.push_back(std::format("Claude Code's own calls of it are redirected to {} only in the sessions Odin starts: install Odin's plugin "
				"(Engines \xE2\x80\xBA Claude Code) for the terminal's claude too.", assigned_name));
	}
	return out;
}

team::RunNames Team::run_names(const std::string& engine, const std::string& model) const {
	engine::Registry& reg = engine::Registry::get();
	team::RunNames r;
	r.engine = reg.engine(engine::choice_engine(engine)).id();
	r.engine_name = reg.engine(r.engine).name();
	r.model = model;
	return r;
}

namespace {

std::vector<std::string> vocabulary() {
	std::vector<std::pair<std::string, std::string>> engines;
	std::vector<std::string> models;
	engine::Registry& reg = engine::Registry::get();
	for (const auto& e : reg.all()) {
		engines.emplace_back(e->id(), e->name());
		engines.emplace_back(e->id(), reg.short_name(e->id()));
		for (const engine::SetupModel& m : engine::setup_of(e->id())->models()) {
			models.push_back(m.value);
			if (!m.label.empty() && m.label.find(' ') == std::string::npos) models.push_back(m.label);
		}
	}
	return team::run_vocabulary(engines, models);
}

} // namespace

std::vector<Team::DocDrift> Team::workflow_drift(const team::Teammate& t, const team::RunNames& before, const team::RunNames& after) const {
	std::vector<DocDrift> out;
	for (const auto& [title, file] : engine::setup_of(config_engine_id())->instructions(setup_context())) {
		(void)title;
		std::string text;
		if (!files::read(file, text)) continue;
		DocDrift d;
		d.file = file;
		d.edits = team::drift_edits(text, t, before, after);
		if (d.edits.empty()) continue;
		d.diff = team::edits_diff(files::generic(file), d.edits);
		out.push_back(std::move(d));
	}
	return out;
}

bool Team::apply_drift(const std::vector<DocDrift>& drift, std::string& error) {
	for (const DocDrift& d : drift) {
		std::string text;
		if (!files::read(d.file, text)) {
			error = "cannot read " + files::generic(d.file);
			return false;
		}
		const std::string updated = team::apply_edits(text, d.edits);
		if (updated != text && !files::write(d.file, updated)) {
			error = "cannot write " + files::generic(d.file);
			return false;
		}
	}
	return true;
}

std::vector<Team::RuleHit> Team::rule_violations(const team::Teammate& t, const team::RunNames& run) const {
	std::vector<RuleHit> out;
	const std::vector<std::string> vocab = vocabulary();
	for (const auto& [title, file] : engine::setup_of(config_engine_id())->instructions(setup_context())) {
		(void)title;
		std::string text;
		if (!files::read(file, text)) continue;
		for (team::EngineRule& r : team::rule_violations(team::parse_engine_rules(text, vocab), t, run)) out.push_back({ file, std::move(r) });
	}
	return out;
}

std::vector<team::TestRun> Team::test_runs(const std::string& id) const {
	std::string text;
	if (!files::read(test_runs_file(id), text)) return {};
	return team::parse_test_runs(text);
}

void Team::save_test_run(const team::TestRun& run) {
	const fs::path file = test_runs_file(run.bot);
	std::error_code ec;
	fs::create_directories(file.parent_path(), ec);
	files::write(file, team::test_runs_json(team::with_run(test_runs(run.bot), run)));
}

} // namespace ed
