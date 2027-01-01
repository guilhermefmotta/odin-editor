#include "team/team.hpp"
#include "core/brand.hpp"
#include "engine/engine.hpp"
#include "engine/engine_quick.hpp"
#include "session/session_model.hpp"
#include "session/text_fit.hpp"
#include "session/activity.hpp"

#include "app/editor_app.hpp"
#include "session/agent_view.hpp"
#include "session/sessions.hpp"
#include "session/agent_protocol.hpp"
#include "core/assets.hpp"
#include "core/files.hpp"
#include "core/json.hpp"
#include "core/process.hpp"
#include "core/raven.hpp"
#include "core/toast.hpp"
#include "engine/engine_setup.hpp"
#include "hub/hub.hpp"
#include "panels/claude_integration.hpp"
#include "engine/run_facts.hpp"
#include "team/mascot_png.hpp"
#include "team/skill_carry.hpp"
#include "team/skill_sources.hpp"
#include "team/team_window.hpp"
#include "workspace/workspace.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <format>

namespace ed {

namespace {

// whose configuration the team reads: the engine in use's (its own agents, skills, MCP servers and
// instructions, as its engine::Setup knows them), whatever engine that is
std::string config_id() { return engine::Registry::get().engine().id(); }
std::shared_ptr<const engine::Setup> config_setup() { return engine::setup_of(config_id()); }
} // namespace

namespace {

using engine::present_on;
using engine::read_skill_sources;
using engine::skill_readers;

fs::path personal_dir() { return files::config_dir() / "teammates"; }

std::vector<fs::path> md_files(const fs::path& dir) {
	std::vector<fs::path> out;
	std::error_code error;
	if (!fs::is_directory(dir, error)) return out;
	for (fs::directory_iterator it(dir, error), end; !error && it != end; it.increment(error)) {
		if (it->path().extension() == ".md" && !it->path().filename().string().ends_with(".memory.md")) out.push_back(it->path());
	}
	std::sort(out.begin(), out.end());
	return out;
}

} // namespace

Team::Team(EditorApp& app) : app_(app) {
	reload();
	window_ = std::make_unique<TeamWindow>(app_, *this);
	// the chat's agent cards name the teammate ("Revi · Review PlanService")
	static Team* self = nullptr;
	self = this;
	session::set_agent_namer([](std::string_view type) -> std::string {
		const team::Teammate* t = self ? self->find(type) : nullptr;
		return t ? t->name : std::string();
	});
	// the editor's plugin publishes the editor's own teammates (the terminal's claude has them too)
	panels::set_plugin_agents([this] { return plugin_agents(); });
	host_session_skills();
	// another workspace: its projects' teammates
	app_.workspace().on_changed([this](bool) { reload(); });
}

Team::~Team() {
	*alive_ = false;
	panels::set_plugin_agents(nullptr);
	session::AgentSession::set_skill_host({});
	session::set_agent_namer(nullptr);
	for (auto& [key, texture] : textures_) {
		if (texture != R_INVALID_ID && Ris_initialized() && Rtexture_is_valid(texture)) Rtexture_destroy(texture);
	}
}

void Team::reload() {
	std::vector<team::Teammate> list = team::builtin_team();
	// the user's own, and their changes to the built-in ones (same id)
	for (const fs::path& file : md_files(personal_dir())) {
		std::string text;
		if (!files::read(file, text)) continue;
		auto t = team::parse_markdown(text);
		if (!t) continue;
		t->file = file;
		const auto it = std::find_if(list.begin(), list.end(), [&](const team::Teammate& b) { return b.id == t->id; });
		if (it != list.end()) {
			t->scope = team::Scope::BuiltIn;
			t->orchestrator = it->orchestrator;
			if (t->orchestrator) t->enabled = true; // Maestro is always there
			*it = std::move(*t);
		} else {
			t->scope = team::Scope::Personal;
			list.push_back(std::move(*t));
		}
	}
	// the enabled Odin plugins' bots (src/plugins): the editor's own, unless the user has one of that id
	for (const team::Teammate& p : plugin_bots_) {
		if (std::none_of(list.begin(), list.end(), [&](const team::Teammate& b) { return b.id == p.id; })) list.push_back(p);
	}
	// what the engine in use has (the user's agents, the project's, Claude Code's plugins'): listed with a
	// face, their files untouched; the engine loads them itself
	const auto config = config_setup();
	const engine::SetupContext ctx = setup_context();
	team::EngineSetup setup = config->discover(ctx);
	// the bots made in Odin for a project on an engine that keeps none of its own (<root>/.odin/agents)
	for (const fs::path& root : ctx.roots) {
		const fs::path odin = root / ".odin" / "agents";
		if (files::same_path(config->project_bots_dir(root), odin)) continue;
		for (const fs::path& file : md_files(odin)) {
			std::string text;
			if (!files::read(file, text)) continue;
			auto t = team::parse_markdown(text);
			if (!t || t->id.empty()) continue;
			t->file = file;
			t->scope = team::Scope::Project;
			if (std::none_of(setup.agents.begin(), setup.agents.end(), [&](const team::Teammate& o) { return o.id == t->id; })) setup.agents.push_back(std::move(*t));
		}
	}
	// the bots of the user's other engines (a ~/.claude/agents bot while Codex is the default one, and so on)
	std::vector<std::shared_ptr<const engine::Setup>> others;
	if (config->id() != "claude") others.push_back(engine::setup_of("claude"));
	for (const auto& e : engine::Registry::get().all())
		if (e->id() != "claude" && e->id() != config->id()) others.push_back(engine::setup_of(e->id()));
	engine::add_other_agents(setup, others, ctx);
	skills_ = std::move(setup.skills);
	mcp_servers_ = std::move(setup.mcp_servers);
	discovery_stamp_ = discovery_stamp();
	// the editor's sidecar: faces, tones and on/off of the agents it did not make, the starter pack
	looks_.clear();
	picked_.clear();
	if (std::string text; files::read(personal_dir() / "looks.json", text)) {
		if (const auto j = Json::parse(text)) {
			starter_pack_ = (*j)["starter_pack"].is_bool() && (*j)["starter_pack"].as_bool();
			for (const Json& e : (*j)["engines"].items())
				if (!e.as_string().empty()) picked_.push_back(e.as_string());
			for (const auto& [id, v] : (*j)["agents"].members()) {
				LookEntry e;
				e.mascot = v["mascot"].as_string();
				e.color = v["color"].as_string();
				e.emoji = v["emoji"].as_string();
				e.tone = v["tone"].as_string();
				e.enabled = !v["enabled"].is_bool() || v["enabled"].as_bool();
				e.engine = v["engine"].as_string();
				e.model = v["model"].as_string();
				e.persona = v["persona"].as_string();
				e.lean = v["lean"].as_string();
				e.terse = v["terse"].as_string();
				for (const auto& [on, model] : v["models"].members())
					if (!model.as_string().empty()) e.models.emplace_back(on, model.as_string());
				looks_[id] = e;
			}
		}
	}
	std::vector<team::Look> taken;
	for (const auto& t : list) taken.push_back({ t.mascot, t.color });
	bool new_looks = false;
	for (team::Teammate& t : setup.agents) {
		// an agent the editor made in a project keeps the face in its file
		const bool own_keys = t.scope == team::Scope::Project && !t.role.empty();
		if (const auto it = looks_.find(t.id); it != looks_.end()) {
			if (!it->second.mascot.empty() && team::mascot(it->second.mascot)) t.mascot = it->second.mascot;
			if (team::parse_hex(it->second.color)) t.color = it->second.color;
			if (!it->second.emoji.empty()) t.emoji = it->second.emoji;
			if (!it->second.tone.empty()) t.tone = team::tone_from(it->second.tone);
			t.enabled = it->second.enabled;
			const LookEntry& look = it->second;
			if (!look.engine.empty() && look.engine != t.engine) {
				// the model its file names is for the engine the file is of
				const std::string own = !t.engine.empty() ? t.engine : t.origin.empty() ? std::string("claude") : t.origin;
				if (!t.model.empty() && look.engine != own && team::models_entry(t, own).empty()) t.models.emplace_back(own, t.model);
				if (look.engine != own) t.model.clear();
				t.engine = look.engine;
			}
			if (!look.model.empty()) t.model = look.model;
			for (const auto& m : look.models) {
				std::erase_if(t.models, [&](const auto& o) { return o.first == m.first; });
				t.models.push_back(m);
			}
			if (!it->second.persona.empty()) t.persona = it->second.persona;
			if (!look.lean.empty()) t.lean = look.lean == "default" ? std::string() : look.lean;
			if (!look.terse.empty()) t.terse = look.terse == "default" ? std::string() : look.terse;
		} else if (!own_keys) {
			const team::Look look = team::assign_look(t.id, taken);
			t.mascot = look.mascot;
			t.color = look.color;
			t.tone = team::Tone::Normal;
			looks_[t.id] = LookEntry{ t.mascot, t.color, t.emoji, std::string(team::tone_key(t.tone)), true };
			new_looks = true;
		}
		if (t.role.empty()) t.role = t.scope == team::Scope::User ? "your agent" : t.scope == team::Scope::Plugin ? "from " + t.plugin : "project agent";
		taken.push_back({ t.mascot, t.color });
		list.push_back(std::move(t));
	}
	if (new_looks) save_looks();
	// the starter pack off: its specialists out of the roster (Maestro stays)
	if (!starter_pack_) {
		for (team::Teammate& t : list) {
			if (t.scope == team::Scope::BuiltIn && !t.orchestrator) t.enabled = false;
		}
	}
	// the selected team: only its bots (Maestro always); their own on/off stays as it is (benched_)
	squads_ = {};
	if (std::string text; files::read(personal_dir() / "teams.json", text)) {
		if (auto parsed = team::parse_squads(text)) squads_ = std::move(*parsed);
	}
	benched_.clear();
	for (team::Teammate& t : list) {
		if (t.enabled && !team::in_squad(squads_.current(), t.id, t.orchestrator)) {
			t.enabled = false;
			benched_.insert(t.id);
		}
	}
	members_ = std::move(list);
	changed();
	refresh_engine_skills();
}

bool Team::set_squads(team::Squads squads, std::string& error) {
	std::error_code ec;
	fs::create_directories(personal_dir(), ec);
	const fs::path file = personal_dir() / "teams.json";
	// a file that no longer reads (edited by hand): kept aside, never lost to the new one
	if (std::string text; files::read(file, text) && !text.empty() && !team::parse_squads(text)) fs::copy_file(file, personal_dir() / "teams.json.broken", fs::copy_options::overwrite_existing, ec);
	if (!files::write(file, team::squads_json(squads))) {
		error = "cannot write " + files::generic(personal_dir() / "teams.json");
		return false;
	}
	agents_dirty_ = true; // the --agents file follows the team
	reload();
	return true;
}

std::vector<team::Skill> Team::squad_skills(const std::vector<team::Skill>& all) const {
	std::vector<team::Skill> out;
	for (const team::Skill& s : all)
		if (team::squad_skill(squads_.current(), s.name)) out.push_back(s);
	return out;
}

void Team::use_engine(const std::string& engine) const {
	if (!engines_used_.insert(engine::choice_engine(engine)).second) return;
	// not from inside a session's start: the read ends in changed()
	post_ui([self = const_cast<Team*>(this), alive = std::weak_ptr<bool>(alive_)] {
		if (const auto a = alive.lock(); a && *a) self->refresh_engine_skills();
	});
}

void Team::set_plugin_bots(std::vector<team::Teammate> bots) {
	plugin_bots_ = std::move(bots);
	reload();
}

void Team::refresh_engine_skills() {
	std::set<std::string> ids = engines_used_;
	ids.insert(engine::Registry::get().engine().id());
	ids.insert(picked_.begin(), picked_.end());
	for (const team::Teammate& t : members_) {
		if (!t.engine.empty() && t.enabled) ids.insert(engine::Registry::get().engine(t.engine).id());
	}
	std::vector<std::pair<std::shared_ptr<const engine::Setup>, bool>> setups; // published to: on this machine
	for (const std::string& id : ids) {
		const team::EngineFact* fact = run_facts().find(id);
		if (fact) setups.emplace_back(engine::setup_of(id), fact->installed);
	}
	engine::SetupContext ctx = setup_context();
	const int generation = ++skills_generation_;
	run_async_slow([this, alive = std::weak_ptr<bool>(alive_), setups = std::move(setups), readers = skill_readers(), ctx = std::move(ctx), generation] {
		const std::vector<engine::SkillSource> sources = read_skill_sources(readers, ctx);
		std::vector<std::string> shared;
		for (const engine::SkillSource& s : sources)
			if (s.shared) shared.push_back(s.name);
		std::vector<team::EngineSkills> found;
		for (const auto& [setup, installed] : setups) {
			if (const fs::path dir = setup->skills_folder(ctx); installed && !dir.empty()) {
				engine::prune_bot_skills(dir, sources);
				engine::publish_bot_skills(shared, sources, dir, {}, present_on(*setup, ctx));
			}
			if (auto skills = engine::engine_skills(*setup, ctx)) found.push_back(std::move(*skills));
		}
		// the ones only Odin finds (a project's .agents/skills): in the one list too
		team::EngineSkills all{ "odin", "Odin", {} };
		for (const engine::SkillSource& s : sources) all.skills.push_back({ s.name, s.description, s.origin });
		found.push_back(std::move(all));
		post_ui([this, alive, found = std::move(found), sources, generation]() mutable {
			const auto a = alive.lock();
			if (!a || !*a || generation != skills_generation_) return;
			engine_skills_ = std::move(found);
			skill_sources_ = std::move(sources);
			skill_sources_read_ = true;
			changed();
		});
	});
}

void Team::set_engine_skills(team::EngineSkills skills) {
	auto it = std::find_if(engine_skills_.begin(), engine_skills_.end(), [&](const team::EngineSkills& e) { return e.engine == skills.engine; });
	if (it == engine_skills_.end()) engine_skills_.push_back(std::move(skills));
	else if (it->skills.size() == skills.skills.size() &&
		std::equal(it->skills.begin(), it->skills.end(), skills.skills.begin(), [](const team::Skill& a, const team::Skill& b) { return a.name == b.name; }))
		return; // the same: nothing to redraw
	else *it = std::move(skills);
	changed();
}

std::string Team::skills_engine(const team::Teammate& t, const std::string& engine) const {
	return engine::Registry::get().engine(!engine.empty() ? engine : !t.engine.empty() ? t.engine : engine::Registry::get().default_id()).id();
}

std::vector<std::string> Team::missing_skills(const team::Teammate& t) const {
	std::vector<std::string> out = team::missing_skills(t, team::skills_of(engine_skills_, skills_engine(t)));
	std::erase_if(out, [&](const std::string& name) {
		return std::any_of(engine_skills_.begin(), engine_skills_.end(), [&](const team::EngineSkills& e) { return team::has_skill(e, name); }) ||
			std::any_of(skill_sources().begin(), skill_sources().end(), [&](const engine::SkillSource& s) { return s.name == name; });
	});
	return out;
}

std::string Team::carried_skills(const team::Teammate& t, const std::string& engine) const {
	const auto setup = engine::setup_of(engine);
	const engine::SetupContext ctx = setup_context();
	if (setup->id() == "claude") {
		// a Claude Code session has every skill (team/session_skills): only a bot without the Skill tool is given its own
		if (t.orchestrator || t.tools.empty() || std::find(t.tools.begin(), t.tools.end(), "Skill") != t.tools.end()) return {};
		return team::carried_skills(skills_used(t).names, skill_sources(), false);
	}
	const bool folder = !setup->skills_folder(ctx).empty();
	const std::set<std::string> there = present_on(*setup, ctx);
	std::vector<engine::SkillSource> left; // the ones the engine cannot read itself
	for (const engine::SkillSource& s : skill_sources())
		if (!there.contains(s.name)) left.push_back(s);
	// with a skills folder the shared ones are on their way there: only the bot's own, should one be missing
	const std::vector<std::string> used = t.orchestrator ? std::vector<std::string>{} : skills_used(t).names;
	if (folder) std::erase_if(left, [&](const engine::SkillSource& s) { return s.shared && std::find(used.begin(), used.end(), s.name) == used.end(); });
	return team::carried_skills(used, left, true);
}

std::string Team::skills_handoff(const team::Teammate& t, const std::string& engine) const {
	const std::string id = skills_engine(t, engine);
	const auto setup = engine::setup_of(id);
	const std::string carried = carried_skills(t, id);
	std::string out;
	if (!t.orchestrator) { // Maestro's prompt lists the skills
		std::vector<std::string> known;
		for (const engine::SkillSource& s : skill_sources()) known.push_back(s.name);
		const team::EngineSkills* on = team::skills_of(engine_skills_, id);
		const team::EngineSkills none{ id, setup->profile().name, {} };
		// an engine that lists its skills to the bot itself (Claude Code, Codex, Antigravity): only the ones the bot relies on
		out = team::skills_handoff(t, on ? *on : none, !setup->profile().lists_skills, known);
	}
	if (!carried.empty()) out += (out.empty() ? "" : "\n") + carried;
	return out;
}

const team::RunFacts& Team::run_facts() const {
	const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
	if (facts_at_ < 0.0 || now - facts_at_ > 1.0 || facts_.default_engine != engine::Registry::get().engine().id() || facts_.picked != picked_) {
		facts_ = engine::run_facts(picked_, [](const std::string& id) {
			std::vector<std::string> out;
			for (const engine::SetupModel& m : engine::setup_of(id)->models()) {
				out.push_back(m.value);
				if (!m.label.empty()) out.push_back(m.label);
			}
			return out;
		});
		facts_at_ = now;
	}
	return facts_;
}

team::RunPlan Team::plan_run(const team::Teammate& t, const team::RunOn& given, const std::optional<team::RunOn>& stage, const std::string& session_engine) const {
	return team::plan_run(t, given, stage, session_engine, run_facts());
}

std::string Team::model_for(const std::string& bot_id, const std::string& engine) const {
	const team::Teammate* t = find(bot_id);
	return t ? team::model_on(*t, engine::choice_engine(engine), run_facts()) : std::string();
}

void Team::set_picked_engines(std::vector<std::string> engines) {
	if (engines == picked_) return;
	picked_ = std::move(engines);
	save_looks();
	reload();
}

void Team::changed() {
	agents_dirty_ = true;
	write_redirects(); // the plugin's hook reads which bots Claude Code must not run itself
	for (const auto& fn : listeners_) fn();
}

const team::Teammate* Team::find(std::string_view id_or_agent_type) const { return team::match_agent(members_, id_or_agent_type); }

std::string Team::config_engine_id() const { return config_id(); }
std::string Team::config_engine_name() const { return engine::Registry::get().engine(config_id()).name(); }
std::string Team::config_folder() const {
	// where a project's bots go, as a folder at the project's top (".claude", ".kiro", ".odin")
	const fs::path dir = config_setup()->project_bots_dir(fs::path());
	return dir.parent_path().empty() ? std::string(".odin") : files::generic(dir.parent_path());
}
std::string Team::user_agents_label() const { return config_setup()->user_agents_label(); }
std::string Team::project_agents_label() const { return config_setup()->project_agents_label(); }

engine::SetupContext Team::setup_context() const {
	std::vector<fs::path> roots;
	for (const WorkspaceRoot& root : app_.workspace().roots().list()) {
		if (!files::is_remote(root.path)) roots.push_back(root.path);
	}
	return engine::default_context(std::move(roots), Hub::editor_skills_dir());
}

const team::Teammate& Team::maestro() const {
	for (const auto& t : members_) {
		if (t.orchestrator) return t;
	}
	return members_.front();
}

const team::Teammate& Team::who(std::string_view subagent_type) const {
	if (const team::Teammate* t = find(subagent_type)) return *t;
	return maestro();
}

bool Team::owns_file(const team::Teammate& t) const {
	return team::editor_own(t) || (t.scope == team::Scope::Project && !t.role.empty() && !t.file.empty() && t.plugin.empty() && looks_.find(t.id) == looks_.end());
}

// the agent as its own file has it (Odin's overrides aside)
static std::optional<team::Teammate> file_agent(const team::Teammate& t) {
	std::string text;
	if (t.file.empty() || !files::read(t.file, text)) return {};
	return team::parse_markdown(text);
}

bool Team::save(const team::Teammate& in, std::string& error, bool write_definition) {
	team::Teammate t = in;
	if (benched_.contains(t.id)) t.enabled = true; // off only while another team is selected: its own on/off is on
	if (!owns_file(t)) {
		// an agent the editor did not make: its face in the sidecar; its own file only when asked (never a
		// plugin's). Its engine / model override stays as it is (set_engine_model changes it)
		const auto before = looks_.find(t.id);
		const std::string kept_engine = before != looks_.end() ? before->second.engine : std::string();
		const std::string kept_model = before != looks_.end() ? before->second.model : std::string();
		const auto kept_models = before != looks_.end() ? before->second.models : decltype(t.models){};
		looks_[t.id] = LookEntry{ t.mascot, t.color, t.emoji, std::string(team::tone_key(t.tone)), t.enabled, kept_engine, kept_model, t.persona, kept_models };
		// its modes: Odin's override when they differ from its file's ("default": the file names one, Odin clears it)
		{
			const auto own = file_agent(t);
			LookEntry& look = looks_[t.id];
			const std::string file_lean = own ? own->lean : std::string(), file_terse = own ? own->terse : std::string();
			look.lean = t.lean == file_lean ? std::string() : t.lean.empty() ? std::string("default") : t.lean;
			look.terse = t.terse == file_terse ? std::string() : t.terse.empty() ? std::string("default") : t.terse;
		}
		save_looks();
		if (write_definition && t.scope != team::Scope::Plugin && !t.file.empty()) {
			// Odin's override never goes into the agent's own file
			const auto own = file_agent(t);
			t.model = own ? own->model : std::string();
			t.models = own ? own->models : decltype(t.models){};
			if (!files::write(t.file, team::to_markdown(t, false))) {
				error = "cannot write " + files::generic(t.file);
				return false;
			}
		}
		reload();
		return true;
	}
	if (t.id.empty()) t.id = team::make_id(t.name);
	fs::path file;
	if (t.scope == team::Scope::Project) {
		const auto& roots = app_.workspace().roots().list();
		if (roots.empty()) {
			error = "no project is open: save it as personal";
			return false;
		}
		file = (t.file.empty() || t.file.parent_path().filename() != "agents") ? config_setup()->project_bots_dir(roots.front().path) / (t.id + ".md") : t.file;
	} else {
		file = personal_dir() / (t.id + ".md");
	}
	std::error_code ec;
	fs::create_directories(file.parent_path(), ec);
	if (!files::write(file, team::to_markdown(t))) {
		error = "cannot write " + files::generic(file);
		return false;
	}
	// renamed / moved: the old file goes
	if (!in.file.empty() && !files::same_path(in.file, file) && in.scope != team::Scope::BuiltIn) fs::remove(in.file, ec);
	reload();
	return true;
}

bool Team::set_engine_model(const std::string& id, const std::string& engine, const std::string& model, std::string& error) {
	// with no engine of its own: the engine that has the model, else the default one
	std::string on = engine;
	if (on.empty()) {
		const team::RunFacts& facts = run_facts();
		on = facts.default_engine;
		if (!model.empty() && !team::model_belongs(model, on, {}, facts)) {
			for (const team::EngineFact& e : facts.engines) {
				if (!team::model_belongs(model, e.id, {}, facts)) continue;
				on = e.id;
				break;
			}
		}
	}
	return set_models(id, engine, { { on, model } }, error);
}

bool Team::set_models(const std::string& id, const std::optional<std::string>& engine, const std::vector<std::pair<std::string, std::string>>& models,
	std::string& error) {
	const team::Teammate* found = find(id);
	if (!found) {
		error = "no bot " + id;
		return false;
	}
	team::Teammate t = *found;
	if (engine) team::set_preferred_engine(t, *engine, run_facts()); // "" the session's engine; "claude" prefers Claude Code
	for (const auto& [on, model] : models) team::set_model_on(t, on, model, run_facts());
	if (owns_file(t)) return save(t, error);
	// the user's / a project's / a plugin's agent: Odin's override, never its file
	auto it = looks_.find(t.id);
	if (it == looks_.end()) it = looks_.emplace(t.id, LookEntry{ t.mascot, t.color, t.emoji, std::string(team::tone_key(t.tone)), t.enabled }).first;
	const auto own = file_agent(t);
	LookEntry& look = it->second;
	look.engine = own && own->engine == t.engine ? std::string() : t.engine;
	// what its own file says already is no override
	look.model = look.engine.empty() && own && t.model == own->model ? std::string() : t.model;
	look.models = t.models;
	if (own) {
		team::Teammate plain = *own;
		plain.origin = t.origin;
		std::erase_if(look.models, [&](const auto& m) { return look.engine.empty() && team::model_on(plain, m.first, run_facts()) == m.second; });
	}
	save_looks();
	reload();
	return true;
}

bool Team::set_persona(const std::string& id, const std::string& persona, std::string& error) {
	const team::Teammate* found = find(id);
	if (!found) {
		error = "no bot " + id;
		return false;
	}
	team::Teammate t = *found;
	if (owns_file(t)) {
		t.persona = persona;
		return save(t, error);
	}
	auto it = looks_.find(t.id);
	if (it == looks_.end()) it = looks_.emplace(t.id, LookEntry{ t.mascot, t.color, t.emoji, std::string(team::tone_key(t.tone)), t.enabled }).first;
	it->second.persona = persona;
	save_looks();
	reload();
	return true;
}

std::vector<team::NativeAgent> Team::native_agents(const std::string& engine) const {
	const auto setup = engine::setup_of(engine::choice_engine(engine));
	if (!engine::runs_native_agents(setup->profile())) return {};
	return setup->native_agents(setup_context());
}

team::PersonaPlan Team::persona_plan(const team::Teammate& t, const std::string& engine) const {
	const std::string id = engine::Registry::get().engine(engine).id();
	use_engine(id);
	// an Odin bot's whole prompt (its tone, how it signs, its notes); an agent file's own body
	// Maestro: its prompt generated for that engine (its roster, the adaptive layer when the user's setup orchestrates)
	const std::string prompt = t.orchestrator && id != "claude" ? maestro_prompt(id)
		: team::editor_own(t)                                    ? team::full_prompt(t, notes_file(t), notes(t))
																 : t.instructions;
	// the agent Odin published for it into the engine (Kiro's, Antigravity's, OpenCode's odin-<id>)
	const auto setup = engine::setup_of(id);
	bool published = false;
	if (setup->caps().publish && team::editor_own(t)) {
		std::error_code ec;
		const fs::path file = setup->published_agent(setup_context(), t.id);
		published = !file.empty() && fs::exists(file, ec);
	}
	team::PersonaPlan plan = team::plan_persona(t, id, native_agents(id), prompt, published);
	// its skills there go with its definition (a delegation's handoff then leaves them out: flow_center's host)
	if (plan.kind == team::PersonaPlan::Kind::Carried) {
		if (const std::string skills = skills_handoff(t, id); !skills.empty()) {
			plan.carried += "\n" + skills;
			plan.skills_chars = skills.size() + 1;
		}
	}
	// its name is a relay in the --agents file (it prefers another engine): here it runs as its real definition
	if (id == "claude" && plan.kind == team::PersonaPlan::Kind::Own && relayed(t.id)) {
		plan.kind = team::PersonaPlan::Kind::Native;
		plan.native = team::definition_name(t.id);
	}
	return plan;
}

team::PersonaPlan Team::persona_plan(const std::string& id, const std::string& engine) const {
	if (const team::Teammate* t = find(id)) return persona_plan(*t, engine);
	return {};
}

void Team::open_panel() { window_->open_panel(); }
void Team::refresh_panel() { window_->refresh_panel(); }
void Team::edit(const std::string& id) {
	if (window_) window_->edit(id);
}

void Team::test(const std::string& command) {
	if (window_) window_->test(command);
}

bool Team::overridden(const std::string& id) const {
	const auto it = looks_.find(id);
	return it != looks_.end() && (!it->second.engine.empty() || !it->second.model.empty() || !it->second.models.empty());
}

fs::path Team::personal_file(const std::string& id) { return personal_dir() / (id + ".md"); }
fs::path Team::looks_file() { return personal_dir() / "looks.json"; }

bool Team::remove(const std::string& id, std::string& error) {
	const team::Teammate* t = find(id);
	if (!t) return false;
	if (t->orchestrator && t->file.empty()) {
		error = "Maestro is always on the team (you can change it)";
		return false;
	}
	if (t->file.empty()) {
		error = "a built-in bot: disable it instead";
		return false;
	}
	std::error_code ec;
	fs::remove(t->file, ec);
	if (ec) {
		error = ec.message();
		return false;
	}
	reload();
	return true;
}

fs::path Team::notes_file(const team::Teammate& t) const {
	if (t.scope == team::Scope::Project && !t.file.empty())
		return t.file.parent_path().parent_path() / "teammates" / (t.id + ".memory.md");
	return personal_dir() / (t.id + ".memory.md");
}

std::string Team::notes(const team::Teammate& t) const {
	std::string text;
	files::read(notes_file(t), text);
	// the last 6 KB: a long memory does not crowd the prompt
	if (text.size() > 6144) text = text.substr(text.size() - 6144);
	return text;
}

bool Team::remember(const std::string& id, const std::string& text) {
	const team::Teammate* t = find(id);
	if (!t || text.empty()) return false;
	const fs::path file = notes_file(*t);
	std::string notes;
	files::read(file, notes);
	const std::time_t now = std::time(nullptr);
	char day[16] = {};
	std::strftime(day, sizeof(day), "%Y-%m-%d", std::localtime(&now));
	notes += std::format("- {} {}\n", day, text);
	std::error_code ec;
	fs::create_directories(file.parent_path(), ec);
	const bool ok = files::write(file, notes);
	agents_dirty_ = true;
	return ok;
}

std::string Team::agents_file() {
	const fs::path file = personal_dir() / "agents.json";
	// an agent added or changed in ~/.claude/agents, a project or a plugin since: read again
	if (discovery_stamp() != discovery_stamp_) reload();
	// the user's own workflow: Maestro adapts to it (a cached review of this setup, else the heuristic
	// one while a review runs in the background)
	review_workflow(false);
	// an engine installed or gone since: other bots have relays
	if (team::redirects_json(redirects()) != agents_redirects_) {
		agents_dirty_ = true;
		write_redirects();
	}
	if (agents_dirty_ || agents_path_.empty()) {
		std::vector<std::pair<fs::path, std::string>> notes;
		for (const auto& t : members_) notes.emplace_back(notes_file(t), this->notes(t));
		std::error_code ec;
		fs::create_directories(file.parent_path(), ec);
		std::string extra;
		// Claude Code's --agents file: the roster written for a Claude Code session
		const std::vector<team::Teammate> roster = roster_for_agents({}, extra, "claude");
		// a bot assigned to another engine: a relay of its name that delegates through Odin (--agents wins over
		// the user's and the project's agents of that name)
		const std::vector<team::Redirect> moved = redirects();
		std::vector<team::BotDefinition> real;
		for (const team::Redirect& r : moved) {
			const team::Teammate* t = find(r.id);
			if (!t) continue;
			real.push_back({ t->id, t->name, team::editor_own(*t) ? team::full_prompt(*t, notes_file(*t), this->notes(*t)) : t->instructions,
				team::model_on(*t, "claude", run_facts()), t->tools });
		}
		files::write(file, team::with_definitions(team::with_relays(team::agents_json(roster, notes, extra), moved), real));
		agents_redirects_ = team::redirects_json(moved);
		agents_dirty_ = false;
		agents_path_ = files::generic(file);
	}
	return agents_path_;
}

bool Team::set_enabled(const std::string& id, bool enabled, std::string& error) {
	const team::Teammate* t = find(id);
	if (!t) return false;
	if (t->orchestrator && !enabled) {
		error = "Maestro is always on the team";
		return false;
	}
	if (enabled && benched_.contains(id)) {
		const team::Squad* s = squads_.current();
		error = std::format("{} is not in the team {}: add it to the team, or pick All bots", t->name, s ? s->name : std::string());
		return false;
	}
	team::Teammate copy = *t;
	copy.enabled = enabled;
	benched_.erase(id); // the user's own on/off, whatever team is selected
	return save(copy, error, false);
}

void Team::set_starter_pack(bool on) {
	starter_pack_ = on;
	save_looks();
	reload();
}

void Team::save_looks() const {
	Json agents = Json::object();
	for (const auto& [id, e] : looks_) {
		Json entry = Json::object({ { "mascot", e.mascot }, { "color", e.color }, { "emoji", e.emoji }, { "tone", e.tone }, { "enabled", e.enabled } });
		if (!e.engine.empty()) entry.set("engine", Json(e.engine));
		if (!e.model.empty()) entry.set("model", Json(e.model));
		if (!e.persona.empty()) entry.set("persona", Json(e.persona));
		if (!e.lean.empty()) entry.set("lean", Json(e.lean));
		if (!e.terse.empty()) entry.set("terse", Json(e.terse));
		if (!e.models.empty()) {
			Json models = Json::object();
			for (const auto& [on, model] : e.models) models.set(on, Json(model));
			entry.set("models", std::move(models));
		}
		agents.set(id, std::move(entry));
	}
	std::error_code ec;
	fs::create_directories(personal_dir(), ec);
	Json out = Json::object({ { "starter_pack", starter_pack_ } });
	if (!picked_.empty()) {
		Json engines = Json::array();
		for (const std::string& e : picked_) engines.push(e);
		out.set("engines", std::move(engines));
	}
	out.set("agents", std::move(agents));
	files::write(personal_dir() / "looks.json", out.dump());
}

// the times of the folders agents come from: cheap, read when a session starts
std::string Team::discovery_stamp() const {
	std::string stamp;
	auto add = [&](const fs::path& dir) {
		std::error_code ec;
		const auto t = fs::last_write_time(dir, ec);
		stamp += ec ? std::string("-;") : std::to_string(static_cast<long long>(t.time_since_epoch().count())) + ";";
	};
	const engine::SetupContext ctx = setup_context();
	for (const fs::path& p : config_setup()->watched(ctx)) add(p);
	for (const auto& e : engine::Registry::get().all()) {
		if (e->id() == config_id()) continue;
		for (const team::AgentDir& d : engine::setup_of(e->id())->agent_dirs(ctx)) add(d.dir);
	}
	for (const fs::path& root : ctx.roots) add(root / ".odin" / "agents");
	return stamp;
}

std::string Team::maestro_roster(std::string_view prefix, const std::string& session_engine) const {
	engine::Registry& registry = engine::Registry::get();
	team::RosterFor on;
	on.session_engine = registry.engine(session_engine).id();
	on.session_name = registry.engine(on.session_engine).name();
	on.config_engine = config_engine_id();
	on.config_name = config_engine_name();
	on.config_folder = config_folder();
	on.user_agents = user_agents_label();
	on.project_agents = project_agents_label();
	// how the session's engine delegates, the instructions it reads itself
	// (the Setup held while its profile is read: setup_of returns a fresh one, gone at the end of the line)
	const auto setup = engine::setup_of(on.session_engine);
	const engine::EngineProfile& session = setup->profile();
	on.native_subagents = session.native_subagents;
	on.instructions = team::setup_source(on.session_engine, on.session_name, session.instructions_files);
	if (const team::Squad* squad = squads_.current(); squad && !squad->skills.empty()) {
		// the selected team's skills only: less for Maestro to read, nothing of the other teams' work
		std::vector<team::EngineSkills> engines = engine_skills_;
		for (team::EngineSkills& e : engines) e.skills = squad_skills(e.skills);
		return team::maestro_section(members_, squad_skills(skills_), mcp_servers_, prefix, engines, on);
	}
	return team::maestro_section(members_, skills_, mcp_servers_, prefix, engine_skills_, on);
}

std::string Team::maestro_prompt(const std::string& session_engine) const {
	std::string extra;
	const std::vector<team::Teammate> roster = roster_for_agents({}, extra, session_engine);
	const auto m = std::find_if(roster.begin(), roster.end(), [](const team::Teammate& t) { return t.orchestrator; });
	if (m == roster.end()) return {};
	std::string out = team::full_prompt(*m, notes_file(*m), notes(*m));
	if (!extra.empty()) out += "\n" + extra;
	return out;
}

std::string Team::setup_source() const {
	return team::setup_source(config_engine_id(), config_engine_name(), config_setup()->profile().instructions_files);
}

bool Team::publish_bots(const std::string& engine_id, bool publish, std::string& message) {
	const std::string id = engine::choice_engine(engine_id);
	const auto setup = engine::setup_of(id);
	std::vector<engine::PublishedBot> bots;
	if (publish) {
		for (const team::Teammate& t : members_) {
			if (!team::editor_own(t) || !t.enabled) continue;
			// an Odin bot's whole prompt; Maestro's written for that engine (its roster, the adaptive layer)
			std::string prompt = t.orchestrator ? maestro_prompt(id) : team::full_prompt(t, notes_file(t), notes(t));
			bots.push_back({ t, std::move(prompt) });
		}
	}
	const engine::OpResult r = publish ? setup->publish_agents(setup_context(), bots) : setup->unpublish_agents(setup_context());
	message = r.ok ? r.command : r.error;
	return r.ok;
}

std::vector<std::pair<std::string, std::string>> Team::plugin_agents() const {
	std::vector<std::pair<std::string, std::string>> out;
	constexpr std::string_view kPrefix = "odin:";
	std::string extra;
	// the editor's Claude Code plugin: the roster written for a Claude Code session
	const std::vector<team::Teammate> roster = roster_for_agents(kPrefix, extra, "claude");
	const std::vector<team::Redirect> moved = redirects();
	for (const auto& t : roster) {
		if (!team::editor_own(t) || !t.enabled) continue;
		// assigned to another engine: published as a relay that delegates through Odin (the hook's fallback)
		if (const team::Redirect* r = team::redirect_for(moved, t.id); r && !t.orchestrator) {
			out.emplace_back(t.id + ".md", team::relay_markdown(*r));
			continue;
		}
		team::Teammate copy = t;
		copy.instructions = team::full_prompt(t, notes_file(t), notes(t));
		copy.models.clear();
		if (t.orchestrator && !extra.empty()) copy.instructions += "\n" + extra;
		out.emplace_back(t.id + ".md", team::to_markdown(copy, false));
	}
	return out;
}

Rid Team::texture(std::string_view mascot, std::string_view color) {
	const std::string key = std::format("{}|{}", mascot, color);
	auto touch = [&] {
		std::erase(texture_order_, key);
		texture_order_.push_front(key);
	};
	if (const auto it = textures_.find(key); it != textures_.end() && Rtexture_is_valid(it->second)) {
		touch();
		return it->second;
	}
	std::string svg;
	if (!assets::read(app_.ui_dir() / "icons" / "mascots" / (std::string(mascot) + ".svg"), svg)) return R_INVALID_ID;
	svg = team::recolor_svg(svg, mascot, color);
	const Rid t = Rtexture_create_from_svg(svg.data(), svg.size(), 1.0f);
	textures_[key] = t;
	touch();
	// bounded: the least recently used faces nobody on the team wears go (colors tried in the form,
	// teammates removed); the team's own faces stay, the widgets showing them keep valid textures
	constexpr size_t kMaxTextures = 128;
	for (auto it = texture_order_.end(); textures_.size() > kMaxTextures && it != texture_order_.begin();) {
		--it;
		const std::string& old = *it;
		if (old == key) continue;
		const bool worn = std::any_of(members_.begin(), members_.end(), [&](const team::Teammate& m) { return std::format("{}|{}", m.mascot, m.color) == old; });
		if (worn) continue;
		if (const auto found = textures_.find(old); found != textures_.end()) {
			if (found->second != R_INVALID_ID && Ris_initialized() && Rtexture_is_valid(found->second)) Rtexture_destroy(found->second);
			textures_.erase(found);
		}
		it = texture_order_.erase(it);
	}
	return t;
}

fs::path Team::mascot_png(const team::Teammate& t) {
	const std::string color = t.color.starts_with("#") ? t.color.substr(1) : t.color;
	const fs::path file = files::config_dir() / "cache" / "mascots" / std::format("{}-{}.png", t.mascot, color);
	std::error_code ec;
	if (fs::exists(file, ec)) return file;
	std::string svg;
	if (!assets::read(app_.ui_dir() / "icons" / "mascots" / (t.mascot + ".svg"), svg)) return {};
	const std::string png = team::mascot_png(team::recolor_svg(svg, t.mascot, t.color), 128);
	if (png.empty()) return {};
	fs::create_directories(file.parent_path(), ec);
	return files::write(file, png) ? file : fs::path();
}

} // namespace ed

namespace ed {

// The team's presence: what each teammate does in the session in front (team/presence, already
// worded), kept as data. The sidebar's TEAM & BOTS rows are gone (docs/plans/multitasking.md B5): the bots
// show under each WORKSPACES row (src/workspace/workspace_bots), the Team window has its own "now".
void Team::show_presence(const std::vector<PresenceLine>& lines, int spin) {
	(void)spin;
	presence_.clear();
	for (const auto& t : members_) {
		if (!t.enabled) continue;
		const auto it = std::find_if(lines.begin(), lines.end(), [&](const PresenceLine& l) { return l.id == t.id; });
		// the name goes: "Maestro is waiting..." -> "waiting..."
		std::string text = it != lines.end() ? it->text : t.role;
		if (it != lines.end()) {
			if (text.starts_with(t.name + " is ")) text = text.substr(t.name.size() + 4);
			else if (text.starts_with(t.name + " ")) text = text.substr(t.name.size() + 1);
		}
		presence_.emplace_back(t.id, session::compact_step(text));
	}
}

} // namespace ed

namespace ed {

// ---------------------------------------------------------------------------
//  The user's own workflow: reviewed once per setup, Maestro adapts to it
// ---------------------------------------------------------------------------

fs::path Team::profile_file(const std::string& hash) const { return files::config_dir() / "team" / ("profile-" + hash + ".json"); }

void Team::save_profile() const {
	if (!profile_ || profile_->hash.empty()) return;
	std::error_code ec;
	fs::create_directories(profile_file(profile_->hash).parent_path(), ec);
	files::write(profile_file(profile_->hash), team::profile_json(*profile_));
}

bool Team::adaptive() const { return team::adaptive_mode(app_.config().team_orchestrator, workflow()); }

std::vector<team::Teammate> Team::roster_for_agents(std::string_view prefix, std::string& maestro_extra, const std::string& session_engine) const {
	std::vector<team::Teammate> roster = members_;
	// an agent file of Claude Code's holds one model: its own engine's
	if (session_engine == "claude")
		for (team::Teammate& t : roster) t.model = team::model_on(t, "claude", run_facts());
	maestro_extra = maestro_roster(prefix, session_engine);
	// the stages the user set to run on another engine / model (the Workflow form): delegate with stage=<name>
	if (profile_) {
		if (const std::string stages = team::stage_overrides_prompt(*profile_); !stages.empty()) maestro_extra += "\n" + stages;
	}
	if (!adaptive()) return roster;
	engine::Registry& registry = engine::Registry::get();
	team::WorkflowOn on;
	on.source = setup_source();
	on.config_engine = config_engine_id();
	on.session_engine = registry.engine(session_engine).id();
	on.session_name = registry.engine(on.session_engine).name();
	// the user's own setup runs the show: Maestro is a thin layer (the roster for reference inside it)
	for (team::Teammate& t : roster) {
		if (t.orchestrator) t.instructions = team::adaptive_maestro_prompt(t, maestro_extra, on);
	}
	maestro_extra.clear();
	return roster;
}

void Team::approve_workflow() {
	if (!profile_) return;
	profile_->approved = true;
	save_profile();
	changed();
}

bool Team::edit_workflow(const std::string& json, std::string& error) {
	auto p = team::parse_profile(json);
	if (!p) {
		error = "Not a workflow profile (JSON with has_orchestrator, summary, stages...)";
		return false;
	}
	p->source = "edited";
	p->hash = profile_ ? profile_->hash : std::string();
	p->approved = true;
	profile_ = std::move(*p);
	save_profile();
	agents_dirty_ = true;
	changed();
	return true;
}

const team::WorkflowProfile* Team::read_workflow() {
	if (!profile_) review_workflow(false);
	return workflow();
}

// The setup is read (small files) where this is called; the review itself runs on a worker and
// never blocks: until it answers, a cached profile of the same setup or the heuristic one serves.
void Team::review_workflow(bool force) {
	const team::SetupText setup = config_setup()->setup_text(setup_context());
	if (!force && profile_ && profile_->hash == setup.hash && (reviewing_ || profile_->source != "heuristic")) return;
	if (!force) {
		std::string text;
		if (files::read(profile_file(setup.hash), text)) {
			if (auto cached = team::parse_profile(text)) {
				cached->hash = setup.hash;
				profile_ = std::move(*cached);
				agents_dirty_ = true;
				if (profile_->source != "heuristic") return;
			}
		}
	}
	if (!profile_ || profile_->hash != setup.hash) {
		profile_ = team::heuristic_profile(setup.text, setup_source());
		profile_->hash = setup.hash;
		agents_dirty_ = true;
	}
	if (reviewing_ && reviewed_hash_ == setup.hash) return;
	reviewing_ = true;
	reviewed_hash_ = setup.hash;
	changed();
	const fs::path cwd = files::config_dir() / "team" / "review";
	// the default engine's one-shot mode (Claude Code when it has none): no tools, no MCP, no session kept
	engine::QuickRequest request;
	request.prompt = setup.text;
	request.system_prompt = team::review_instructions(config_engine_name(), setup_source());
	// the engine's cheapest answer; on Claude Code (the default one, or the fallback of an engine without a
	// one-shot mode) [team] review_model instead of the tier's haiku
	request.tier = engine::Tier::Cheap;
	request.claude_model = app_.config().team_review_model;
	request.json = true;
	engine::QuickCommand command = setup.text.empty() ? engine::QuickCommand {} : engine::quick_command_for({}, request);
	// a stand-in claude (tests, a wrapper) when the review would run on Claude Code: the heuristic profile stays
	const char* stand_in = brand::env("CLAUDE_CMD");
	if (command.engine_id == "claude" && stand_in && *stand_in) command = {};
	std::weak_ptr<bool> alive = alive_;
	run_async([this, alive, setup, command, cwd] {
		std::optional<team::WorkflowProfile> reviewed;
		if (!command.argv.empty() && command.error.empty()) {
			const engine::QuickResult r = engine::run_quick(command, cwd);
			if (r.ok) reviewed = team::parse_profile(r.text);
		}
		post_ui([this, alive, setup, reviewed] {
			const auto a = alive.lock();
			if (!a || !*a) return;
			if (reviewed_hash_ == setup.hash) reviewing_ = false;
			// the user's own edits (the form, the assistant) made meanwhile stay
			if (!reviewed || (profile_ && (profile_->hash != setup.hash || profile_->source == "edited"))) {
				changed();
				return;
			}
			const bool first = !profile_ || profile_->source == "heuristic";
			team::WorkflowProfile p = *reviewed;
			p.source = "review";
			p.hash = setup.hash;
			p.approved = true; // the review is trusted as is: "Edit..." corrects it, nobody has to approve it
			profile_ = std::move(p);
			save_profile();
			agents_dirty_ = true;
			changed();
			if (first) {
				std::string line = profile_->has_orchestrator ? std::format("your {} runs its own orchestrator; Maestro follows it", setup_source())
														  : std::string("no orchestrator of your own; Maestro orchestrates your bots");
				const team::Teammate& m = maestro();
				// informative only (a later review after the setup changed updates the card silently)
				app_.toast().show_as(texture(m.mascot, m.color), Toast::Kind::Info, std::format("{} Maestro learned your workflow: {}", m.emoji, line));
			}
		});
	});
}

} // namespace ed
