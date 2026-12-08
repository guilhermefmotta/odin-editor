// The Claude hub: one modal with what the user's Claude Code is made of, beyond the sessions.
//
// - Connectors: every MCP server (~/.claude.json, the projects' .mcp.json, the plugins'), where
//   it is declared, its transport, the names of its environment variables (never the values),
//   which teammates name its tools, and the status the running sessions reported for it
//   (connected / failed / needs-auth: the init line of stream-json). The editor never changes
//   that setup: it copies the `claude mcp …` command, opens the file, or opens a terminal.
// - Skills: every skill (the user's, the projects', the plugins', the editor's own), its
//   SKILL.md rendered; "Save as Skill" drafts one from the last finished turn of the session in
//   front (a template at once, a cheap model on demand), reviewed in an editor, saved into the
//   project (.claude/skills) or as the editor's (published through its Claude Code plugin).
// - Memory: each teammate's notes (what `remember` kept), read and edited.
// - Team (premium): the Team Workspace — a company's shared teammates, skills, approval rules and
//   routine templates, pulled by members and published by admins through Odin Cloud.
// - Packs & templates: templates of teammates to add; teammates and skills exported to a
//   .cedpack file or into a project's .claude folder (shared through git); a pack imported from
//   a file, a URL or a git repository after a preview of what it adds or replaces. Text only:
//   nothing of a pack is ever run.
//
// And the deliverable previews (hub/preview): an HTML report, a CSV table, a PDF.
// Nothing runs while the modal is closed.
#pragma once

#include "app/module.hpp"
#include "engine/kiro_model.hpp"
#include "hub/hub_model.hpp"
#include "account/team_workspace.hpp"

#include <Raven.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace ed {

namespace fs = std::filesystem;
class ModalPanel;
class RichList;
namespace claude {
class ChatView;
class Conversation;
}
namespace hub {
class Preview;
}

class Hub : public Module {
public:
	enum class Tab { Connectors, Skills, Memory, Packs, Kiro, Team };
	explicit Hub(EditorApp& app);
	~Hub() override;
	void init() override;

	void open(Tab tab);
	// the Skills tab on one skill (its folder, else its name: "plugin:name" too); false: not listed
	bool open_skill(const std::string& name, const fs::path& dir);
	// a skill drafted from the last finished turn of the session in front, opened for review
	void save_turn_as_skill();
	// a deliverable (HTML, CSV / TSV, PDF, Office) shown in its preview; false: not one
	bool preview(const fs::path& path);
	// PDF / Office documents: opened with the system's program (they are not text); false: not one
	bool open_binary_deliverable(const fs::path& path);

	// the editor's own skills (<config>/skills), published through its plugin
	static fs::path editor_skills_dir();

	// a session's engine reported its MCP servers (claude/agent_view_engine): the Connectors tab follows
	void mcp_changed();

	// tests: the modal's state as text, an action by its label
	std::string test_dump() const;
	void test_action(const std::string& label);
	void test_select(int index);
	// a pack file imported / the ticked ones exported to a file, without the file dialogs
	void test_import(const std::string& path);
	void test_export(const std::string& path);

private:
	struct Action {
		std::string label, tip;
		std::function<void()> run;
		bool primary = false;
	};
	bool build();
	void show_tab(Tab tab);
	void fill();
	void fill_connectors();
	void fill_skills();
	void fill_memory();
	void fill_packs();
	// Kiro: its specs (tasks handed to an agent), steering files, agents; the team published to it
	void fill_kiro();
	void kiro_detail(size_t index);
	void publish_kiro_team(bool publish);
	void fill_import();
	// Team Workspace (premium, docs/cloud.md): the team, its members (admins), what it shares;
	// pull for everyone, publish for admins; an explanation for those without a Team plan
	void fill_team();
	void team_detail(size_t index);
	void load_team(bool force);
	void pull_team();
	void publish_team();
	void select_changed();
	void set_actions(std::vector<Action> item, std::vector<Action> global);
	void show_markdown(const std::string& title, const std::string& markdown);
	void show_editor(const std::string& title, const std::string& text);
	std::string editor_text() const;
	void set_status(const std::string& text);
	std::vector<fs::path> project_roots() const;
	fs::path project_root() const; // where "into the project" writes: the session's folder, else the workspace's
	std::string filter() const;

	// connectors: the session in front does the actions its engine can (sign in, reconnect, on /
	// off), a terminal the rest; `tools_of`: the detail shows that server's tools
	void mcp_detail(size_t index);
	std::string mcp_tools_of_;
	void open_terminal(const std::string& title, const std::string& typed);
	// skills
	void skill_detail(size_t index);
	void start_draft(std::string text, std::string origin);
	void improve_draft();
	void save_draft(bool into_project);
	// memory
	void memory_detail(size_t index);
	// packs
	void template_detail(size_t index);
	void export_pack(bool into_project);
	void import_from_file();
	void import_from_url(bool git);
	void load_pack(hub::Pack pack, std::string origin);
	void apply_import();
	std::map<std::string, std::string> existing_agents() const;
	std::map<std::string, std::string> existing_skills() const;

	static void on_button(Rid button, void* user_data);
	static void on_filter(Rid input, const char* text, void* user_data);

	std::unique_ptr<ModalPanel> modal_;
	std::unique_ptr<RichList> list_;
	std::unique_ptr<claude::Conversation> doc_conv_;
	std::unique_ptr<claude::ChatView> doc_view_;
	std::unique_ptr<hub::Preview> preview_;
	Rid root_ = R_INVALID_ID, filter_ = R_INVALID_ID, title_ = R_INVALID_ID, status_ = R_INVALID_ID;
	Rid detail_box_ = R_INVALID_ID, editor_box_ = R_INVALID_ID, editor_ = R_INVALID_ID;
	std::vector<std::pair<Rid, Tab>> tabs_;
	std::vector<Rid> item_buttons_, global_buttons_;
	std::vector<Action> item_actions_, global_actions_;
	Tab tab_ = Tab::Connectors;
	uint32_t revision_ = 0;

	// what the list shows (rows point into these)
	std::vector<hub::McpServer> servers_;
	std::vector<hub::SkillFile> skills_;
	std::vector<size_t> shown_; // the list's rows -> index into the tab's vector (SIZE_MAX: a header)
	// the Kiro tab's rows
	struct KiroRow {
		enum class Kind { Spec, Task, Steering, Agent } kind = Kind::Spec;
		size_t index = 0, task = 0;
	};
	std::vector<engine::kiro::Spec> kiro_specs_;
	std::vector<engine::kiro::Steering> kiro_steering_;
	std::vector<team::Teammate> kiro_agents_;
	std::vector<KiroRow> kiro_rows_;

	// the skill draft under review ("" none)
	bool drafting_ = false, improving_ = false;
	hub::TurnDigest draft_turn_;
	std::string draft_origin_;

	// a pack being imported (its plan; included per item)
	bool importing_ = false;
	hub::Pack pack_;
	std::string pack_origin_;
	std::vector<hub::ImportItem> plan_;
	std::vector<bool> include_;
	// the export: what is ticked (agent ids, skill names)
	bool exporting_ = false;
	std::vector<std::pair<std::string, bool>> export_agents_, export_skills_;
	std::string test_export_path_;

	// the Team tab
	account::TeamInfo team_;
	bool team_loaded_ = false, team_loading_ = false, team_busy_ = false;
	std::string team_error_, team_note_;
	std::vector<account::TeamAsset> team_local_; // what this computer can publish
	std::vector<bool> team_ticks_;

	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace ed
