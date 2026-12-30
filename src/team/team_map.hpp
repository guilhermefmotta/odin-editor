// The Team map ("Team: Map of the Bots...", the Team modal's "Map"): the team drawn, in a modal. Maestro sits
// in the centre and the bots around it (team/team_map_model lays them out), each with its face, its color, its
// role and the engine it runs on. A bot at work is lit in its state's color, with a line from whoever called it
// (Maestro, or another bot); the others have a faint line to Maestro. A click opens the bot's form.
//
// The bots come from Team, who works from the activity model: both live, the map is redrawn when they change.
#pragma once

#include "core/raven.hpp"
#include "team/team_faces.hpp"
#include "team/team_map_model.hpp"

#include <Raven.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace ed {

class EditorApp;
class ModalPanel;
class Team;

class TeamMap {
public:
	// `edit`: opens a bot's form; `create`: a new one's
	TeamMap(EditorApp& app, Team& team, std::function<void(const std::string& id)> edit, std::function<void()> create);
	~TeamMap();
	TeamMap(const TeamMap&) = delete;
	TeamMap& operator=(const TeamMap&) = delete;

	void open();
	void refresh(); // the team changed (nothing while it is closed)

	// EDITOR_RUN "team:map:...": dump (each bot, its box in the window, its state, who called it),
	// hover:<id> (the pointer over it: "down,up" then clicks it), demo (some bots at work), close
	void test(const std::string& command);

private:
	using Face = teamfaces::Face;
	bool build();
	bool live() const;
	int at(float x, float y) const;
	const Face* find(const std::string& id) const;
	void draw_node(RPainter* p, const Face& n, float scale, bool centre);
	static void paint(Rid widget, RPainter* p, float width, float height, void* user_data);
	static int event(Rid widget, const REvent* event, void* user_data);

	EditorApp& app_;
	Team& team_;
	std::function<void(const std::string&)> edit_;
	std::function<void()> create_;
	std::unique_ptr<ModalPanel> modal_;
	Rid canvas_ = R_INVALID_ID, font_ = R_INVALID_ID, bold_ = R_INVALID_ID, summary_ = R_INVALID_ID;
	std::vector<Face> nodes_; // the first one is Maestro
	std::string hovered_, pressed_;
	float pan_x_ = 0, pan_y_ = 0, press_x_ = 0, press_y_ = 0, start_x_ = 0, start_y_ = 0;
	bool down_ = false, moved_ = false, overflows_ = false, demo_ = false;
	float phase_ = 0; // the dots that run along the live lines, 0..1
	Timer tick_;
	int listener_ = 0;
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace ed
