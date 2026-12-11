// The assistant's team tools on the running editor: the Team (team/team: the same calls the Team
// window makes), the engines of the registry with what was detected of them, their models as the
// flows' cache (<config>/models.json) keeps them.
#pragma once

#include "assistant/team_tools.hpp"

#include <memory>

namespace ed {
class EditorApp;
}

namespace ed::assistant {

std::unique_ptr<TeamStore> app_team_store(EditorApp& app);

} // namespace ed::assistant
