// "Team: Engines and Models...": the setup of the user's engines and bots, a modal in two steps. First the
// engines they want to use (the installed ones offered, several allowed), then a grid with a row per bot, a
// column per picked engine and a model popup per cell, filled in with what each bot uses now
// (team/engine_grid_model). Save keeps the engines (Team::set_picked_engines) and the cells that changed
// (Team::set_models). The Team window's "Engines & models..." opens it too.
#pragma once

#include "team/engine_grid_model.hpp"

#include <Raven.h>

#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace ed {

class EditorApp;
class ModalPanel;
class Team;

class EngineGridSheet {
public:
	EngineGridSheet(EditorApp& app, Team& team);
	~EngineGridSheet();
	EngineGridSheet(const EngineGridSheet&) = delete;
	EngineGridSheet& operator=(const EngineGridSheet&) = delete;

	void open();
	bool is_open() const;
	// tests and screenshots (EDITOR_RUN "team:setup:..."): pick:<ids by +>, next, back, set:<bot>:<engine>:<model>,
	// save, dump
	void test(const std::string& command);

private:
	bool build();
	void render_engines();
	void render_grid();
	// what the checkboxes / the popups say now, kept over a new drawing
	void read_engines();
	void read_cells();
	void next();
	void back();
	void save();

	struct Hit {
		std::function<void()> fn;
	};
	void on_click(Rid button, std::function<void()> fn);
	static void on_hit(Rid button, void* user_data);

	EditorApp& app_;
	Team& team_;
	std::unique_ptr<ModalPanel> modal_;
	Rid root_ = R_INVALID_ID, body_ = R_INVALID_ID, head_ = R_INVALID_ID, note_ = R_INVALID_ID;
	Rid back_ = R_INVALID_ID, next_ = R_INVALID_ID;
	int step_ = 0;                                    // 0 the engines, 1 the grid
	std::vector<std::string> engines_;                // ticked, in the registry's order
	std::vector<std::pair<std::string, Rid>> boxes_;  // engine, its checkbox
	team::EngineGrid before_, grid_;
	std::vector<std::vector<Rid>> cells_;             // a popup per row and column
	std::vector<std::unique_ptr<Hit>> hits_;
	bool listening_ = false;
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace ed
