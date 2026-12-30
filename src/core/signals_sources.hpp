// The events of the bus (core/signals.hpp) the plugins need (docs/plans/plugins.md G3 / G4), from where
// they happen, with what a listener can use:
//   file_opened        file.path, file.name, file.rel                  (a document opened in a tab)
//   workspace_switched workspace.id, workspace.root, workspace.name    (another workspace shown)
//   session_started    session.id, session.kind, session.bot, session.engine, session.title, workspace.id
//   session_ended      the same                                         (its view closed / gone)
//   activity_changed   session.id, activity.state, activity.need, activity.snippet, workspace.id,
//                      counts.needs_you / working / error / unread     (a bot's state moved)
//   config_changed     config.section, config.key, config.value        (Settings, a plugin's setting)
// file_saved, pipeline_*, build_failed, container_*... are emitted where they were already.
#pragma once

#include <string>

namespace ed {

class EditorApp;
class Json;

namespace signals_sources {

// listens to the editor's modules (once; ContribUi::init)
void install(EditorApp& app);
// the editor closes: nothing more is emitted
void uninstall();
// config_changed for a key written to editor.toml (`value` as JSON text or a plain string)
void config_written(const std::string& section, const std::string& key, const std::string& value);

} // namespace signals_sources

} // namespace ed
