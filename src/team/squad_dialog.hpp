// The modal that picks a team's bots and skills (docs/plans/bot-teams.md): a checkbox per bot (Maestro is in
// every team, not listed), a checkbox per skill (none ticked: every skill), OK / Cancel.
#pragma once

#include "team/squads.hpp"
#include "team/teammate.hpp"

#include <Raven.h>

#include <optional>
#include <vector>

namespace ed::team {

// the team with the bots and skills ticked; nullopt when cancelled. `bots`: every bot the user has (their
// own on/off aside: a bot off stays off in any team); `skills`: the skills Odin knows
std::optional<Squad> edit_squad(Rid window, const Squad& squad, const std::vector<Teammate>& bots, const std::vector<Skill>& skills);

} // namespace ed::team
