// What a bot's run is decided on (team/bot_run.hpp), read from the engine registry: which engines are
// installed and signed in, and the models each one lists. Cheap (the PATH, a few stats): called where a run
// starts. Also in the background service (daemon/): no window, no Raven.
#pragma once

#include "engine/engine_catalog.hpp"
#include "team/bot_run.hpp"

#include <functional>
#include <string>
#include <vector>

namespace ed::engine {

// signed in as far as its files and variables say (the profile's credential_files / credential_env under `home`).
// True when it cannot be told: an engine that says nothing of it, one that works without an account (OpenCode's
// free models), Codex keeping its login in the system's keyring or using a provider of its own (config.toml).
// `codex_home`: $CODEX_HOME ("" ~/.codex)
bool signed_in(const EngineProfile& p, const fs::path& home, const std::function<bool(const std::string&)>& has_env, const std::string& codex_home = {});

// every engine of the registry. `models_of`: what an engine listed (its values, names, resolved ids; the
// editor's models cache), added to what its profile knows. `picked`: the engines the user picked
team::RunFacts run_facts(const std::vector<std::string>& picked, const std::function<std::vector<std::string>(const std::string& engine)>& models_of = {});

} // namespace ed::engine
