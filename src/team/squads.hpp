// Teams of bots (docs/plans/bot-teams.md): named groups of bots, each for one kind of work (Impl, MKT...).
// The active team isolates its bots: the ones outside it are off Maestro's roster, the --agents file and the
// sidebar, and the team's skills (when it names some) are the only ones Maestro is told of. No team active:
// every bot, as before. Kept in <config>/teammates/teams.json. Pure: no window, no files (the Team reads and
// writes the text).
#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ed::team {

struct Squad {
	std::string id;   // "impl", "mkt" (from the name; unique)
	std::string name; // "Impl", "Marketing"
	std::vector<std::string> bots;   // bot ids in it (Maestro is in every team, never listed)
	std::vector<std::string> skills; // the skills it uses; {} every skill
	std::string workflow;            // the flow it follows (.odin/flows/<name>.yml; "" the session's default)
};

struct Squads {
	std::string active; // the team selected ("" none: every bot)
	std::vector<Squad> list;

	const Squad* find(std::string_view id) const;
	Squad* find(std::string_view id);
	// the selected team (nullptr none, or it was deleted)
	const Squad* current() const;
	// a new team named `name`: its id made from the name (unique); returns it
	Squad& add(std::string_view name);
	// removed; the active one removed leaves no team active
	bool remove(std::string_view id);
	bool rename(std::string_view id, std::string_view name);
	// selected ("" none); false when there is no such team
	bool select(std::string_view id);
};

// an id from a name: lower case, letters / digits, '-' between words ("Team MKT" -> "team-mkt"; "" -> "team")
std::string squad_id(std::string_view name);

// the bot is in the team (Maestro, the orchestrator, always is); no team: every bot is
bool in_squad(const Squad* squad, std::string_view bot_id, bool orchestrator);
// the skill is the team's: no team, or a team that names none, keeps every skill
bool squad_skill(const Squad* squad, std::string_view skill);

// the sidebar header: "Team & Bots" / "Team & Bots (Impl)"
std::string squad_title(const Squad* squad);

// <config>/teammates/teams.json
std::string squads_json(const Squads& squads);
std::optional<Squads> parse_squads(std::string_view json);

} // namespace ed::team
