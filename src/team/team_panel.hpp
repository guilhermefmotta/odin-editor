// The sidebar's TEAM & BOTS, above WORKSPACES: the team as a list of conversations. A row per bot that is on, Maestro
// first: its face, its name, what it does now or said last, and when (its state's word while it works, a blue dot
// when it finished and nobody looked). A click opens the bot's form; the header's buttons open the map
// (team/team_map) and a new bot's form. Hidden or moved as any panel (Settings › Sidebar).
#pragma once

#include "core/raven.hpp"
#include "team/squads.hpp"
#include "team/team_faces.hpp"
#include "team/teammate.hpp"

#include <Raven.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace ed {

class TeamPanel {
public:
	// `edit`: opens a bot's form
	TeamPanel(EditorApp& app, Team& team, std::function<void(const std::string& id)> edit);
	~TeamPanel();
	TeamPanel(const TeamPanel&) = delete;
	TeamPanel& operator=(const TeamPanel&) = delete;

	void refresh(); // the team or what it does changed (nothing while the panel is hidden or folded)

	// EDITOR_RUN "team:panel:...": dump, hover:<id> (the pointer over it: "down,up" clicks it), demo
	void test(const std::string& command);

private:
	int at(float x, float y) const;
	// the header's Teams button (docs/plans/bot-teams.md): pick the team at work, make / rename / delete one,
	// choose its bots and skills (team/squad_dialog)
	void open_teams_menu();
	static void on_menu_item(Rid item, void* user_data);
	bool save_teams(team::Squads squads);
	void select_team(const std::string& id);
	void new_team();
	void edit_team(const std::string& id);
	void rename_team(const std::string& id);
	void delete_team(const std::string& id);
	std::vector<team::Teammate> team_bots() const;
	std::vector<team::Skill> team_skills() const;
	Rid header_ = R_INVALID_ID, menu_ = R_INVALID_ID;
	std::vector<std::function<void()>> menu_actions_;
	// the panel as high as the team needs (at most half of the sidebar), until the user drags its edge
	void fit_height(float needed);
	static void paint(Rid widget, RPainter* p, float width, float height, void* user_data);
	static int event(Rid widget, const REvent* event, void* user_data);

	EditorApp& app_;
	Team& team_;
	std::function<void(const std::string&)> edit_;
	Rid canvas_ = R_INVALID_ID, font_ = R_INVALID_ID, bold_ = R_INVALID_ID;
	std::vector<teamfaces::Face> faces_; // the first one is Maestro; the bots that are off are left out
	std::string hovered_, pressed_;
	float scroll_ = 0, over_ = 0; // `over_`: how much of it is under the panel's bottom
	float needed_ = 0, fitted_ = 0; // the height the team takes; the one its pane was given for it (0: not yet)
	bool demo_ = false;
	int listener_ = 0;
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace ed
