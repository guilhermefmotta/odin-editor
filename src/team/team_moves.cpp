// Bots that move between engines: the Team's side (team.hpp; the logic in team/bot_move and
// engine/bot_skills). Skills published to the engine a bot runs on, the redirects of Claude Code's own
// sub-agent calls, the workflow files kept in step with the bots' engines, the test runs.
#include "team/team.hpp"

#include "core/files.hpp"
#include "core/json.hpp"
#include "engine/engine.hpp"
#include "engine/engine_setup.hpp"
#include "panels/claude_integration.hpp"
#include "team/skill_sources.hpp"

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
	skill_sources_ = engine::read_skill_sources(engine::skill_readers(), setup_context());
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

engine::BotSkillsStatus Team::bot_skills(const team::Teammate& t, const std::string& engine) const {
	const std::string id = skills_engine(t, engine);
	const auto setup = engine::setup_of(id);
	const engine::SetupContext ctx = setup_context();
	return engine::bot_skills_status(skills_used(t).names, skill_sources(), setup->skills_folder(ctx), engine::present_on(*setup, ctx));
}

engine::BotSkillsPublish Team::publish_bot_skills(const team::Teammate& t, const std::string& engine, const std::set<std::string>& overwrite) {
	const std::string id = skills_engine(t, engine);
	const auto setup = engine::setup_of(id);
	const engine::SetupContext ctx = setup_context();
	engine::BotSkillsPublish r = engine::publish_bot_skills(skills_used(t).names, skill_sources(true), setup->skills_folder(ctx), overwrite, engine::present_on(*setup, ctx));
	if (!r.written.empty()) {
		skill_sources(true);
		refresh_engine_skills(); // its card's "skills: N of M" and the handoffs see them
	}
	return r;
}

std::vector<team::Redirect> Team::redirects() const {
	return team::redirects_for(members_, engine_names(), [this](const team::Teammate& t) {
		const team::RunPlan p = plan_run(t, {}, {}, "claude");
		return std::pair(p.engine, p.model);
	});
}

bool Team::relayed(const std::string& id) const {
	const auto list = redirects();
	return std::any_of(list.begin(), list.end(), [&](const team::Redirect& r) { return r.id == id; });
}

std::string Team::bench_reason(const std::string& id) const {
	if (!benched_.contains(id)) return {};
	const team::Squad* s = squads_.current();
	const team::Teammate* t = find(id);
	return std::format("{} is not in the team {} selected in Odin: use a bot of the team, or ask the user to add it to the team "
					   "(or to pick All bots).",
		t && !t->name.empty() ? t->name : id, s ? s->name : std::string("selected"));
}

std::vector<std::string> Team::benched_skills() const {
	std::vector<std::string> out;
	const team::Squad* s = squads_.current();
	if (!s || s->skills.empty()) return out;
	std::vector<std::string> names;
	for (const engine::SkillSource& k : skill_sources()) names.push_back(k.name);
	for (const team::Skill& k : skills_) names.push_back(k.name);
	for (const team::EngineSkills& e : engine_skills_)
		for (const team::Skill& k : e.skills) names.push_back(k.name);
	std::sort(names.begin(), names.end());
	names.erase(std::unique(names.begin(), names.end()), names.end());
	for (std::string& n : names)
		if (!n.empty() && !team::squad_skill(s, n)) out.push_back(std::move(n));
	return out;
}

std::vector<std::string> Team::benched_skill_rules() const {
	std::vector<std::string> out;
	for (const std::string& n : benched_skills()) out.push_back("Skill(" + n + ")");
	return out;
}

void Team::write_redirects() {
	// the bots on other engines (delegated) and the ones out of the selected team (denied)
	std::vector<team::Redirect> list = redirects();
	const team::Squad* squad = squads_.current();
	for (team::Redirect& r : team::benched_for(members_, benched_, squad ? squad->name : std::string())) list.push_back(std::move(r));
	const std::string text = team::redirects_json(list);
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
