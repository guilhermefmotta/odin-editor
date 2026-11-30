// Talking to the background service (`custom_editor --daemon`) from the editor or the command
// line: it writes <config>/daemon/daemon.json with its IPC endpoint while it runs. Blocking calls
// (a local socket / pipe: milliseconds); the editor makes them off the UI thread where it can.
#pragma once

#include "core/json.hpp"

#include <optional>
#include <string>

namespace ed::daemon {

// its endpoint from daemon.json ("" when it does not run)
std::string service_endpoint();
// it runs and answers
bool service_running();
// a request; nullopt with `error` when it does not run or answered an error
std::optional<Json> service_call(const std::string& method, Json params, std::string& error);

// the running editor (its IPC endpoint, <config>/ipc/current.json): a request to it; nullopt when
// no editor runs
std::optional<Json> editor_call(const std::string& method, Json params, std::string& error);

} // namespace ed::daemon
