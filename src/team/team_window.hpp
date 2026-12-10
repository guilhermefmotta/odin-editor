// The Team window (team.show): the roster as cards (edit, duplicate, enable, remove),
// who works now in the session in front, the decisions its teammates wrote, and the
// team's good practices. And the teammate form (team.new / Edit…): name, role, what
// it is for, its mascot in any color, tone, model, tools, scope, instructions, with a
// lint of the definition and "Draft with Claude".
#pragma once

#include "team/teammate.hpp"

#include <Raven.h>

#include <deque>
#include <memory>
#include <string>
#include <vector>

namespace ed {

class EditorApp;
class ModalPanel;
class Team;

class TeamWindow {
public:
	TeamWindow(EditorApp& app, Team& team);
	~TeamWindow();
	void open();
	// a new one (from scratch, or a copy of `from`)
	void edit_new(const team::Teammate* from = nullptr);
	void edit(const std::string& id);

private:
	void build_roster();
	void fill_roster();
	void fill_workflow();
	void build_form();
	void fill_form(const team::Teammate& t);
	team::Teammate read_form() const;
	void update_preview();
	void save_form();
	void draft_with_claude();

	struct Binding {
		TeamWindow* self;
		int action;
		std::string value;
	};
	static void on_click(Rid button, void* user_data);
	static void on_text(Rid, const char*, void* user_data);

	EditorApp& app_;
	Team& team_;
	Rid overlay_ = R_INVALID_ID;
	std::unique_ptr<ModalPanel> roster_modal_, form_modal_;
	Rid starter_ = R_INVALID_ID, filter_ = R_INVALID_ID;
	std::string filter_text_; // lower case
	Rid roster_ = R_INVALID_ID, cards_ = R_INVALID_ID, now_ = R_INVALID_ID, decisions_ = R_INVALID_ID;
	std::deque<Binding> bindings_, form_bindings_, workflow_bindings_;
	Rid workflow_ = R_INVALID_ID, workflow_text_ = R_INVALID_ID;
	bool workflow_editing_ = false;

	// the form
	Rid form_ = R_INVALID_ID, f_name_ = R_INVALID_ID, f_role_ = R_INVALID_ID, f_description_ = R_INVALID_ID, f_color_ = R_INVALID_ID;
	Rid f_instructions_ = R_INVALID_ID, f_preview_ = R_INVALID_ID, f_lint_ = R_INVALID_ID, f_title_ = R_INVALID_ID, f_status_ = R_INVALID_ID;
	Rid f_all_tools_ = R_INVALID_ID, f_model_ = R_INVALID_ID, model_menu_ = R_INVALID_ID;
	std::vector<std::string> model_values_;
	void pick_model();
	// a card's Engine ▾ (`engines`) / Model ▾ quick switch
	void quick_switch(const std::string& id, bool engines);
	std::string quick_id_;
	std::vector<std::pair<std::string, Rid>> f_tools_;     // tool, checkbox
	std::vector<std::pair<std::string, Rid>> f_tone_btns_, f_model_btns_, f_engine_btns_, f_scope_btns_, f_mascot_btns_;
	team::Teammate editing_;
	bool editing_existing_ = false;
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace ed
