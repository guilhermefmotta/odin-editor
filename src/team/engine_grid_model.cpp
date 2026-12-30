// The setup grid as data (engine_grid_model.hpp)
#include "team/engine_grid_model.hpp"

#include <algorithm>

namespace ed::team {

std::vector<std::string> suggested_engines(const std::vector<Teammate>& team, const RunFacts& facts) {
	const auto installed = [&](const std::string& id) {
		const EngineFact* e = facts.find(id);
		return e && e->installed;
	};
	std::vector<std::string> out;
	for (const std::string& id : facts.picked)
		if (installed(id)) out.push_back(id);
	if (!out.empty()) return out;
	// the registry's order
	for (const EngineFact& e : facts.engines) {
		const bool used = e.id == facts.default_engine || std::any_of(team.begin(), team.end(), [&](const Teammate& t) {
			return t.enabled && (t.engine == e.id || !models_entry(t, e.id).empty());
		});
		if (used && e.installed) out.push_back(e.id);
	}
	return out;
}

EngineGrid make_grid(const std::vector<Teammate>& team, const std::vector<std::string>& engines, const RunFacts& facts,
	const std::function<std::vector<ModelEntry>(const std::string& engine)>& choices) {
	EngineGrid g;
	for (const std::string& id : engines) {
		GridColumn c{ id, facts.name_of(id), choices ? choices(id) : std::vector<ModelEntry>{} };
		if (c.choices.empty() || !c.choices.front().value.empty()) c.choices.insert(c.choices.begin(), ModelEntry{ "", "Default" });
		else c.choices.front().label = "Default";
		g.columns.push_back(std::move(c));
	}
	for (const bool lead : { true, false }) {
		for (const Teammate& t : team) {
			if (!t.enabled || t.orchestrator != lead) continue;
			GridRow r{ t.id, t.name.empty() ? t.id : t.name, t.mascot, t.color, t.engine, {} };
			for (GridColumn& c : g.columns) {
				std::string model = model_on(t, c.engine, facts);
				// as the list writes it; one it does not have (typed by the user) stays offered
				if (const int at = model_index(c.choices, model); at >= 0) model = c.choices[static_cast<size_t>(at)].value;
				else c.choices.push_back({ model, model });
				r.models.push_back(std::move(model));
			}
			g.rows.push_back(std::move(r));
		}
	}
	return g;
}

void carry_picks(const EngineGrid& from, EngineGrid& to) {
	for (GridRow& row : to.rows) {
		const auto was = std::find_if(from.rows.begin(), from.rows.end(), [&](const GridRow& r) { return r.bot == row.bot; });
		if (was == from.rows.end()) continue;
		for (size_t c = 0; c < to.columns.size(); ++c) {
			for (size_t f = 0; f < from.columns.size() && f < was->models.size(); ++f) {
				if (from.columns[f].engine != to.columns[c].engine) continue;
				const std::string& model = was->models[f];
				auto& choices = to.columns[c].choices;
				if (const int at = model_index(choices, model); at >= 0) row.models[c] = choices[static_cast<size_t>(at)].value;
				else {
					choices.push_back({ model, model });
					row.models[c] = model;
				}
			}
		}
	}
}

std::vector<GridChange> grid_changes(const EngineGrid& before, const EngineGrid& after) {
	std::vector<GridChange> out;
	for (const GridRow& row : after.rows) {
		const auto was = std::find_if(before.rows.begin(), before.rows.end(), [&](const GridRow& r) { return r.bot == row.bot; });
		GridChange change{ row.bot, {} };
		for (size_t i = 0; i < after.columns.size() && i < row.models.size(); ++i) {
			const std::string& engine = after.columns[i].engine;
			const auto column = std::find_if(before.columns.begin(), before.columns.end(), [&](const GridColumn& c) { return c.engine == engine; });
			const size_t at = static_cast<size_t>(column - before.columns.begin());
			const bool same = was != before.rows.end() && column != before.columns.end() && at < was->models.size() && was->models[at] == row.models[i];
			if (!same) change.models.emplace_back(engine, row.models[i]);
		}
		if (!change.models.empty()) out.push_back(std::move(change));
	}
	return out;
}

} // namespace ed::team
