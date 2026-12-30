// The setup of the user's engines and bots as data: first the engines they want to use, then a grid with a
// row per bot, a column per picked engine and the model of each cell, filled in with what the bots have now.
// The modal (team/engine_grid) draws it; what changed is saved by Team::set_models. Pure (tests/unit_bot_run.cpp).
#pragma once

#include "team/bot_run.hpp"
#include "team/model_choices.hpp"

#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace ed::team {

struct GridColumn {
	std::string engine, name;
	std::vector<ModelEntry> choices; // "Default" first, then the engine's models
};
struct GridRow {
	std::string bot, name, mascot, color;
	std::string prefers;             // its `engine:` ("" the session's)
	std::vector<std::string> models; // a model per column ("" the engine's default)
};
struct EngineGrid {
	std::vector<GridColumn> columns;
	std::vector<GridRow> rows;
};

// the engines ticked at first: the picked ones that are installed, else the default one and those the enabled
// bots prefer or have a model for
std::vector<std::string> suggested_engines(const std::vector<Teammate>& team, const RunFacts& facts);
// the enabled bots (the orchestrator first) on `engines`; `choices`: an engine's models (model_entries)
EngineGrid make_grid(const std::vector<Teammate>& team, const std::vector<std::string>& engines, const RunFacts& facts,
	const std::function<std::vector<ModelEntry>(const std::string& engine)>& choices);
// the cells a bot has otherwise now, per bot: engine -> model, as Team::set_models takes them
struct GridChange {
	std::string bot;
	std::vector<std::pair<std::string, std::string>> models;
};
// what was picked in `from`, put in the cells `to` has too (Back and Next, a model list that came in)
void carry_picks(const EngineGrid& from, EngineGrid& to);
std::vector<GridChange> grid_changes(const EngineGrid& before, const EngineGrid& after);

} // namespace ed::team
