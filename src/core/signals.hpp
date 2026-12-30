// What happened in the editor, told to whoever listens (the inbox, routines): a watched pipeline
// failed or passed, a build failed, a container became unhealthy or exited, a file was saved, a
// merge request got a comment... One plain bus on the UI thread: a source emits, listeners get
// it at once; with nobody listening an emit costs a lookup.
#pragma once

#include <functional>
#include <map>
#include <string>

namespace ed::signals {

// The kinds plugins also get (docs/plans/plugins.md G3), emitted by core/signals_sources.cpp with the
// vars it lists: a file opened in a tab, another workspace shown, a session's view opened / gone, a
// bot's state moved, a setting written (Settings, a plugin's [plugins.<id>])
inline constexpr const char* kFileOpened = "file_opened";
inline constexpr const char* kWorkspaceSwitched = "workspace_switched";
inline constexpr const char* kSessionStarted = "session_started";
inline constexpr const char* kSessionEnded = "session_ended";
inline constexpr const char* kActivityChanged = "activity_changed";
inline constexpr const char* kConfigChanged = "config_changed";

struct Signal {
	std::string kind;                         // "pipeline_failed", "build_failed", "file_saved"...
	std::string dir;                          // the repository / folder it is about ("" none)
	std::map<std::string, std::string> vars;  // what a routine's prompt can use ({{pipeline.url}}...)
	std::string get(const std::string& key) const {
		const auto it = vars.find(key);
		return it == vars.end() ? std::string() : it->second;
	}
};

using Listener = std::function<void(const Signal&)>;
// UI thread only; returns an id for unsubscribe
int subscribe(Listener listener);
void unsubscribe(int id);
void emit(const Signal& signal);
// someone listens (a source may skip building a signal nobody wants)
bool wanted();

} // namespace ed::signals
