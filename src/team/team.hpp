// The team of the editor: the built-in teammates (team/teammate.cpp), the user's own
// (<config>/teammates/<id>.md, also where a built-in one's changes are kept), the engine in
// use's own agents (engine::Setup::discover) and the project's (<root>/.claude/agents/<id>.md on
// Claude Code, <root>/.odin/agents on an engine that keeps none: shared through the repository).
// Hands them to Claude (an --agents file), draws their mascots in any color, keeps their notes.
#pragma once

#include "engine/bot_skills.hpp"
#include "engine/engine_setup.hpp"
#include "team/bot_move.hpp"
#include "team/bot_run.hpp"
#include "team/claude_config.hpp"
#include "team/persona.hpp"
#include "team/session_skills.hpp"
#include "team/squads.hpp"
#include "team/teammate.hpp"
#include "team/workflow.hpp"

#include <Raven.h>

#include <filesystem>
#include <functional>
#include <list>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace ed {

namespace fs = std::filesystem;

// a presence row for the sidebar (team/presence, already worded)
struct PresenceLine {
	std::string id, mascot, color, text;
	int state = 0; // team::Presence::State
	std::string session, task; // the session it works in; its side task ("" the session's main agent): its ✕ stops it
};

class EditorApp;
class TeamWindow;
namespace session {
class AgentSession;
}

class Team {
public:
	explicit Team(EditorApp& app);
	~Team();

	// read again (built-in + personal + the open workspace's projects)
	void reload();
	const std::vector<team::Teammate>& members() const { return members_; }
	const team::Teammate* find(std::string_view id_or_agent_type) const;
	// whoever did it: the teammate of a subagent type, else Maestro (the face of the main session)
	const team::Teammate& who(std::string_view subagent_type) const;
	const team::Teammate& maestro() const;
	// whose configuration the team reads: the engine in use's (engine::Setup: its own agents, skills, MCP
	// servers, instructions). Its id, its name ("Claude Code", "Codex"), the folder at a project's top a bot made
	// in Odin for the project goes in (".claude", ".kiro"; ".odin" for an engine that keeps no agents of its own)
	// and its agents folders as the UI names them ("~/.claude/agents", ".claude/agents"; "" none)
	std::string config_engine_id() const;
	std::string config_engine_name() const;
	std::string config_folder() const;
	std::string user_agents_label() const;
	std::string project_agents_label() const;
	// the open workspace's (local) projects, as an engine::Setup reads them
	engine::SetupContext setup_context() const;
	// the editor's own bots as `engine`'s own agents ("" the engine in use; engine::Setup::publish_agents:
	// Kiro, Antigravity, OpenCode), or removed from it; `message` says what was done or why not
	bool publish_bots(const std::string& engine, bool publish, std::string& message);

	// kept as a Markdown agent file (personal: <config>/teammates; project: <root>/.claude/agents).
	// An agent the editor did not make (user / project / plugin): its face, tone and on/off in the
	// editor's looks.json; its own file rewritten only with `write_definition` (the user confirmed;
	// never a plugin's)
	bool save(const team::Teammate& t, std::string& error, bool write_definition = true);
	// its engine and model (the Team window's quick switch): the editor's own teammates saved in their
	// file; an agent the editor did not make (the user's, a project's, a plugin's) gets an override in
	// the editor's looks.json, its own file untouched
	bool set_engine_model(const std::string& id, const std::string& engine, const std::string& model, std::string& error);
	// the same with its models on several engines at once (engine id -> model, "" the engine's default); the
	// engines not named keep theirs. `engine`: nullopt leaves its preference as it is
	bool set_models(const std::string& id, const std::optional<std::string>& engine, const std::vector<std::pair<std::string, std::string>>& models,
		std::string& error);

	// ---- where a bot runs (team/bot_run.hpp) ----
	// what is installed, signed in, listed and picked now (kept for a second)
	const team::RunFacts& run_facts() const;
	// the engine and model a run of the bot gets: `session_engine` the engine of the session that starts it
	team::RunPlan plan_run(const team::Teammate& t, const team::RunOn& given = {}, const std::optional<team::RunOn>& stage = {},
		const std::string& session_engine = {}) const;
	// the model bot `bot_id` uses on `engine` ("" the engine's default, or no such bot): a session that moves
	// to another engine takes this one
	std::string model_for(const std::string& bot_id, const std::string& engine) const;
	// the engines the user wants to use (the setup's first step); {} every one
	const std::vector<std::string>& picked_engines() const { return picked_; }
	void set_picked_engines(std::vector<std::string> engines);
	// a session runs on `engine` from now on: the user's and Odin's skills are copied there (once, on a worker)
	void use_engine(const std::string& engine) const;
	// an agent the editor did not make whose engine / model the editor overrides
	bool overridden(const std::string& id) const;
	// its persona on other engines (team/persona.hpp: "" auto, "carry", "native:<name>"): the editor's own
	// bots in their file, an agent it did not make in its override (its file untouched)
	bool set_persona(const std::string& id, const std::string& persona, std::string& error);
	// an engine's own agents (its files, the open workspace's projects): the persona picker's list
	std::vector<team::NativeAgent> native_agents(const std::string& engine) const;
	// what a session of the bot on `engine` ("" the default one) gets: its native agent, or its definition carried
	team::PersonaPlan persona_plan(const team::Teammate& t, const std::string& engine) const;
	team::PersonaPlan persona_plan(const std::string& id, const std::string& engine) const;
	// its engine / model are saved in its own file (the editor's teammates, a project agent the editor
	// made); else they are an override of Odin's (looks.json), its file untouched
	bool owns_file(const team::Teammate& t) const;
	// in Maestro's roster or not (an agent the editor did not make: its file untouched)
	bool set_enabled(const std::string& id, bool enabled, std::string& error);
	// the editor's starter specialists (Revi, Fixo, Nó, Bugsy, Testa, Lancha) on or off
	bool starter_pack() const { return starter_pack_; }
	void set_starter_pack(bool on);
	// what the engine in use has besides the agents (for Maestro's roster)
	const std::vector<team::Skill>& skills() const { return skills_; }
	const std::vector<std::string>& mcp_servers() const { return mcp_servers_; }
	// each engine's skills (engine::Setup's discovery, read on a worker when the team is read again and
	// when the Engines window reads an engine): the roster's one list of skills, the bots' checks, handoffs
	const std::vector<team::EngineSkills>& engine_skills() const { return engine_skills_; }
	void set_engine_skills(team::EngineSkills skills);
	// the engine a bot runs on as its skills go: `engine`, else its own, else the default one
	std::string skills_engine(const team::Teammate& t, const std::string& engine = {}) const;
	// its declared skills found nowhere on this machine (every other one reaches it on any engine)
	std::vector<std::string> missing_skills(const team::Teammate& t) const;
	// what the bot is told of its skills on `engine`: the ones that engine has (team::skills_handoff), and the ones it
	// cannot read there (a project's, a plugin's; all of them without a skills folder) in words
	// (team/skill_carry). "" nothing
	std::string skills_handoff(const team::Teammate& t, const std::string& engine) const;
	// a skill was saved, imported or deleted: every engine's copies and the lists follow (on a worker); an open session
	// hears of it with its next message
	void skills_changed() { refresh_engine_skills(); }
	// Maestro's roster (claude_config's maestro_section); prefix: how the editor's own are named;
	// `session_engine`: the engine Maestro's session runs on ("" the default one)
	std::string maestro_roster(std::string_view prefix = {}, const std::string& session_engine = {}) const;
	// Maestro's whole prompt for a session on `session_engine` (its instructions or the adaptive thin layer,
	// tone, notes, the roster written for that engine): what it carries to an engine other than Claude Code
	std::string maestro_prompt(const std::string& session_engine) const;
	// the editor's own teammates as agent files for its Claude Code plugin (<id>.md, prompt included)
	std::vector<std::pair<std::string, std::string>> plugin_agents() const;
	// where the editor keeps a teammate of its own (<config>/teammates/<id>.md) and the overrides of the
	// agents it did not make (<config>/teammates/looks.json): the assistant's Undo keeps them before a change
	static fs::path personal_file(const std::string& id);
	static fs::path looks_file();
	// a built-in one goes back to how it comes; Maestro is never removed
	bool remove(const std::string& id, std::string& error);
	// the --agents file of the sessions the editor starts (written when the team changed)
	std::string agents_file();
	fs::path notes_file(const team::Teammate& t) const;
	std::string notes(const team::Teammate& t) const;
	// a line the teammate learned (the MCP tool `remember`)
	bool remember(const std::string& id, const std::string& text);

	// the mascot in a color, as a texture (cached per mascot and color)
	Rid texture(std::string_view mascot, std::string_view color);
	// a PNG of it for desktop notifications (<config>/cache/mascots/<mascot>-<color>.png)
	fs::path mascot_png(const team::Teammate& t);

	// who does what in the session in front (rows of team/presence; spin: the animation step), kept as
	// data: the sidebar's TEAM & BOTS is gone, the bots show under each WORKSPACES row
	void show_presence(const std::vector<struct PresenceLine>& lines, int spin);
	// tests: each enabled teammate and what it does now ("working… 3s", else its role)
	const std::vector<std::pair<std::string, std::string>>& presence_rows() const { return presence_; }
	// each teammate's queued tasks (agentmsg): "☰ n" on its rows under WORKSPACES
	void set_queue_counts(std::map<std::string, size_t> counts) { queue_counts_ = std::move(counts); }
	size_t queue_count(const std::string& id) const {
		auto it = queue_counts_.find(id);
		return it == queue_counts_.end() ? 0 : it->second;
	}

	// ---- bots that move between engines (team/bot_move.hpp, engine/bot_skills.hpp; src/team/team_moves.cpp) ----
	// every skill Odin can read (each engine's skills folders, the projects', the plugins', Odin's own): where a
	// bot's skills are published from. Read again with `refresh` (files: cheap, a few folders)
	const std::vector<engine::SkillSource>& skill_sources(bool refresh = false) const;
	// the skills the bot uses: its `skills:`, else the known skills its prompt names
	team::SkillUse skills_used(const team::Teammate& t) const;
	// where they stand on `engine` ("" its own): available there, missing, edited since Odin published them
	engine::BotSkillsStatus bot_skills(const team::Teammate& t, const std::string& engine = {}) const;
	// published into that engine's skills folder: the missing and outdated ones; an edited copy only when named in
	// `overwrite` (the user said so)
	engine::BotSkillsPublish publish_bot_skills(const team::Teammate& t, const std::string& engine = {}, const std::set<std::string>& overwrite = {});
	// the bots Claude Code's own Task / Agent calls are redirected for (<config>/bot-redirects.json, the
	// plugin's PreToolUse hook; the relays of the sessions' --agents file)
	std::vector<team::Redirect> redirects() const;
	// what its card warns of: an engine that calls it natively and cannot be redirected (Kiro, Antigravity),
	// Claude Code without Odin's plugin (only the sessions Odin starts are redirected then)
	std::vector<std::string> redirect_warnings(const team::Teammate& t) const;
	// how an engine and model read in a document ("codex", "Codex", "astra"); "" engine: the default one
	team::RunNames run_names(const std::string& engine, const std::string& model) const;
	// the workflow files (the config engine's instructions: CLAUDE.md, AGENTS.md...) that name the bot with its
	// engine / model as it was, and the lines to update for `after` (offered as a diff, never applied silently)
	struct DocDrift {
		fs::path file;
		std::vector<team::LineEdit> edits;
		std::string diff;
	};
	std::vector<DocDrift> workflow_drift(const team::Teammate& t, const team::RunNames& before, const team::RunNames& after) const;
	// the user applied them: each file rewritten with its edits (a line changed since is left as it is)
	bool apply_drift(const std::vector<DocDrift>& drift, std::string& error);
	// the engine rules of the workflow files a run of the bot on `run` breaks
	struct RuleHit {
		fs::path file;
		team::EngineRule rule;
	};
	std::vector<RuleHit> rule_violations(const team::Teammate& t, const team::RunNames& run) const;
	// a bot's test runs (<config>/teammates/test-runs/<id>.json), newest first
	std::vector<team::TestRun> test_runs(const std::string& id) const;
	void save_test_run(const team::TestRun& run);

	// ---- the user's own workflow (team/workflow) ----
	// the profile of their setup: reviewed once per setup (a cheap model, in the background), a
	// heuristic one meanwhile; nullopt before anything was read
	const team::WorkflowProfile* workflow() const { return profile_ ? &*profile_ : nullptr; }
	bool reviewing() const { return reviewing_; }
	// Maestro follows the user's CLAUDE.md instead of the editor's orchestration rules
	bool adaptive() const;
	// the profile as the user wants it: approved, edited (JSON), reviewed again
	void approve_workflow();
	bool edit_workflow(const std::string& json, std::string& error);
	// the profile now: read (a cached review, else the heuristic one) when it never was
	const team::WorkflowProfile* read_workflow();
	void review_workflow(bool force);

	// the sidebar's TEAM & BOTS (team/team_panel): made after the sidebar; drawn again when it is shown
	void open_panel();
	void refresh_panel();
	// a bot's form (the Team window's Edit bot)
	void edit(const std::string& id);
	// tests and screenshots (EDITOR_RUN "team:..."): the Team window's (team_window.hpp)
	void test(const std::string& command);

	// ---- teams of bots (team/squads, docs/plans/bot-teams.md) ----
	// the user's teams (<config>/teammates/teams.json) and the selected one (nullptr: every bot). The selected
	// team isolates its bots: the others are off the roster, the --agents file and the sidebar (their own
	// on/off untouched), and the team's skills (when it names some) are the only ones Maestro is told of
	const team::Squads& squads() const { return squads_; }
	const team::Squad* squad() const { return squads_.current(); }
	// saved, then the team read again (the roster and the sidebar follow)
	bool set_squads(team::Squads squads, std::string& error);
	// a bot left out by the selected team (it is on otherwise)
	bool benched(const std::string& id) const { return benched_.contains(id); }
	// why a call of it (delegate, message_agent, queue_task) is refused: it is out of the selected team; "" it is not
	std::string bench_reason(const std::string& id) const;
	// the skills out of the selected team (it names some): a Claude Code session started now disallows them
	std::vector<std::string> benched_skills() const;
	// the same as Claude Code's --disallowedTools rules: "Skill(<name>)"
	std::vector<std::string> benched_skill_rules() const;

	// told when the team changed (saved, removed, reloaded)
	void listen(std::function<void()> fn) { listeners_.push_back(std::move(fn)); }
	// the bots the enabled plugins bring (src/plugins/plugin_manager): listed as the editor's own after
	// the user's (one of the user's with the same id wins), each one's `plugin` naming its plugin; reloads
	void set_plugin_bots(std::vector<team::Teammate> bots);

private:
	void changed();
	EditorApp& app_;
	std::unique_ptr<TeamWindow> window_;
	std::vector<team::Teammate> members_;
	std::vector<team::Teammate> plugin_bots_; // set_plugin_bots
	std::map<std::string, Rid> textures_; // "mascot|#color"
	std::list<std::string> texture_order_; // most recently used first (the cache is bounded)
	std::vector<std::function<void()>> listeners_;
	bool agents_dirty_ = true;
	std::vector<std::pair<std::string, std::string>> presence_; // a teammate -> what it does now (show_presence)
	std::map<std::string, size_t> queue_counts_;            // a teammate -> its queued tasks (agentmsg)
	std::string agents_path_;
	bool starter_pack_ = false; // off until the user turns it on: the roster is their own agents and Maestro
	std::vector<team::Skill> skills_;
	team::Squads squads_;
	std::set<std::string> benched_; // on, but out of the selected team
	std::vector<team::Skill> squad_skills(const std::vector<team::Skill>& all) const;
	std::vector<std::string> mcp_servers_;
	std::vector<team::EngineSkills> engine_skills_;
	int skills_generation_ = 0;
	mutable std::vector<engine::SkillSource> skill_sources_;
	mutable bool skill_sources_read_ = false;
	// <config>/bot-redirects.json written again (the team changed)
	void write_redirects();
	std::string agents_redirects_; // the redirects the --agents file was written with
	std::string carried_skills(const team::Teammate& t, const std::string& engine) const;
	// Claude Code is given a relay under the bot's name (redirects): a session of it there runs as its real definition
	bool relayed(const std::string& id) const;
	// what each open session knows of the skills: its engine, their stamps at its last turn (team_skills.cpp)
	struct SkillsTold {
		std::string engine;
		engine::SkillStamps stamps;
	};
	std::map<std::string, SkillsTold> skills_told_;
	void host_session_skills();
	std::vector<std::string> session_skill_dirs(const session::AgentSession& s);
	std::string session_skills_text(const session::AgentSession& s, bool fresh, const std::string& message);
	std::vector<std::string> picked_;
	mutable std::set<std::string> engines_used_; // engines a session ran on since Odin started
	mutable team::RunFacts facts_;
	mutable double facts_at_ = -1.0;
	std::string redirects_written_;
	// every engine in use (the default one, the picked ones, the bots', the sessions'): the shared skills
	// published to it, then its skills read again, on a worker
	void refresh_engine_skills();
	std::string discovery_stamp_; // the agent folders' times when read: a session start reads them again when they moved
	std::string discovery_stamp() const;
	void save_looks() const;
	struct LookEntry {
		std::string mascot, color, emoji, tone;
		bool enabled = true;
		std::string engine; // the engine its sessions run on ("" the default)
		std::string model;  // the model the editor runs it with ("" its file's)
		std::string persona; // its persona on other engines (team/persona.hpp; "" auto)
		std::vector<std::pair<std::string, std::string>> models; // its models per engine ("default" the engine's)
		std::string lean, terse; // its Lean / Terse levels (modes/modes.hpp; "" its file's)
	};
	std::map<std::string, LookEntry> looks_;
	std::optional<team::WorkflowProfile> profile_;
	bool reviewing_ = false;
	std::string reviewed_hash_; // the setup a review ran (or runs) for
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
	fs::path profile_file(const std::string& hash) const;
	void save_profile() const;
	// the orchestrator's prompt for this mode (adaptive: a thin layer over the user's own setup), for a
	// session on `session_engine`
	std::vector<team::Teammate> roster_for_agents(std::string_view prefix, std::string& maestro_extra, const std::string& session_engine = {}) const;
	// how the texts name where the user's workflow is written (team::setup_source of the config engine)
	std::string setup_source() const;
};

} // namespace ed
