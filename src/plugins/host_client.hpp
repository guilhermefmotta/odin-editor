// The editor's side of the plugin host protocol (docs/plans/plugins.md G3, docs/plugins.md): starts
// odin-plugin-host (beside odin-editor) on demand with stdio pipes, loads / unloads the code plugins
// in it, routes the plugins' requests to the editor's handlers and answers them, forwards the event
// bus (core/signals) as `event` notifications and runs plugin commands (command.invoke).
//
// The editor is the authority on permissions: every request is checked against the plugin's grants
// (<config>/plugins/state.json, G1; a --plugin-dev plugin gets what its manifest declares) before a
// handler sees it. A host that crashes or stops answering is restarted with its plugins, up to 3 times
// in 5 minutes; at the next crash plugins stay off, with a notice, until "Plugins: Restart Plugin
// Host". A plugin that fails (an error, its budget, its memory) is unloaded by the host and its
// contributions removed here; it can be loaded again (Plugins, Restart).
//
// Events: a plugin gets the bus's signals, but never `activity_changed` (the AI plugins' center sends
// the counts to those granted ai:sessions), `session_*` only with ai:sessions (they carry titles), and
// `config_changed` only for its own settings.
//
// `odin-editor --plugin-dev <folder>` (ODIN_PLUGIN_DEV): that folder's plugin is loaded from source,
// loaded again when one of its files changes, and the Plugin Log shows its lines and errors.
//
// In an ssh / wsl / container workspace the host runs there, beside odin-server (remote/remote_plugins),
// each plugin's folder copied next to it; workspace.* and process.spawn are the remote's (run_on).
//
// A native plugin's program (plugins/native_hub) is attached here: what it asks is checked and answered as
// a Lua plugin's, its commands, events and tools go to it.
//
// The plugin manager (plugin_manager) decides what is loaded and owns the declared commands; ai.* is
// answered by plugin_ai_app (set_handler).
#pragma once

#include "core/json.hpp"

#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace ed {
class EditorApp;
namespace remote {
class Host;
}
}

namespace ed::plugins {

namespace fs = std::filesystem;
struct Installed;

struct LoadSpec {
	std::string id, name, version;
	fs::path dir;
	std::string main = "main.lua";
	std::string source = "dev"; // index | file | url | dev (state.json's "source")
	// what the plugin may do: for "dev" these (the manifest's permissions); for the others the
	// editor reads the grants of state.json on every request (these are what plugin.load tells the host)
	std::vector<std::string> granted;
	Json settings = Json::object(); // the manifest's defaults overlaid with [plugins.<id>]
	struct Command {
		std::string id, title, keys;
	};
	std::vector<Command> commands; // declared in the manifest and in the command registry already (the plugin manager)
	Json limits;                     // { time_ms, instructions, memory_mb }: stricter than the host's
};

class HostClient {
public:
	// a handler of a host-to-editor method: `params` carries "plugin"; reply once (any thread is fine: it posts to the UI)
	using Reply = std::function<void(bool ok, Json value)>;
	using Handler = std::function<void(const std::string& plugin, const Json& params, Reply reply)>;

	static HostClient& of(EditorApp& app);
	void init();
	void shutdown();

	// where the plugins run: a remote (its odin-plugin-host), or this computer (null). True when it changed:
	// the host was stopped, and the plugins are to be loaded again
	bool run_on(std::shared_ptr<remote::Host> machine);

	// a native plugin: its program instead of the Lua host (plugins/native_hub starts and stops it)
	struct Program {
		// a request to it (command.invoke, ai.tool.call); `done` on the UI thread, may be empty
		std::function<void(const std::string& method, Json params, std::function<void(bool ok, const Json& value)> done)> request;
		std::function<void(const std::string& kind, Json data)> event;
	};
	enum class ProgramState { Running, Restarting, GaveUp, Failed };
	void attach(LoadSpec spec, Program program); // it is starting
	void program_state(const std::string& id, ProgramState state, const std::string& why);
	void program_dir(const std::string& id, const std::string& dir); // its folder on the remote
	void program_log(const std::string& id, const std::string& level, const std::string& text);
	// what it asks of the editor: checked, then answered; `reply` empty: a notification
	void program_request(const std::string& id, const std::string& method, const Json& params, Reply reply, Reply denied);
	// its settings now: the manifest's defaults with the user's over them
	Json settings(const std::string& id) const;

	// starts the host when it is not running; `done` gets the host's answer (ok, or the error)
	void load(LoadSpec spec, std::function<void(bool ok, const std::string& error)> done = {});
	void unload(const std::string& id);
	bool loaded(const std::string& id) const;
	std::vector<std::string> loaded_ids() const;
	// command.invoke; `done` gets the command's result or the error text
	// (a plugin that is loading: once it is loaded)
	void invoke(const std::string& id, const std::string& command, Json args, std::function<void(bool ok, const Json& value)> done = {});
	// a plugin's command run for the user or a caller: `done` empty when nobody waits (the palette): then a
	// failure is a toast and the log's
	void run(const std::string& id, const std::string& command, const Json& args, std::function<void(Json result, std::string error)> done);
	// any request to the host (ai.tool.call); `done` as invoke's
	void request(const std::string& method, Json params, std::function<void(bool ok, const Json& value)> done);
	// what the user lets a plugin do now ({} when it is not loaded, or disabled)
	std::vector<std::string> granted(const std::string& id) const;
	// loading, loaded, failed, stopped (the host gave up); "" not loaded. `why`: the failure
	std::string state(const std::string& id, std::string* why = nullptr) const;
	// an `event` notification to every plugin (or the one `only`); kept for one that is loading
	void send_event(const std::string& kind, Json data, const std::string& only = {});
	// told when a plugin failed (the host unloaded it) or the host gave up
	void on_failed(std::function<void(const std::string& id, const std::string& reason)> listener);
	// told when a plugin's contributions go: unloaded, failed, loaded again, the host ended
	void on_forget(std::function<void(const std::string& id)> listener);
	// told when a plugin's state changed (loading, loaded, failed...)
	void on_state(std::function<void()> listener);
	// a --plugin-dev plugin read (again): the plugin manager puts its [contributes] in and loads it
	void on_develop(std::function<void(const Installed& plugin)> apply);
	// the handler of a method (plugin_ai_app's ai.*)
	void set_handler(const std::string& method, Handler handler);

	bool running() const;
	bool disabled() const; // stopped: 3 restarts in 5 minutes and one more crash
	void restart_host();   // off and on again (and the crash count forgotten)
	void open_log();
	bool dialog_open() const; // a plugin's own (ui.quickpick, ui.input, ui.modal)
	// --plugin-dev: that folder's plugin, loaded now and again on every change
	void develop(const fs::path& folder);

	// EDITOR_RUN "plugins:<what>" (after PluginManager::test took its own): dev:<folder>, dump, log, logclose, invoke:<command>[:k=v;k=v],
	// event:<kind>[:k=v;...], killhost, restart, reload, pick:<n>, filter:<t>, input:<text>,
	// modal:<button>, cancel, dialog
	void test(const std::string& what);

private:
	explicit HostClient(EditorApp& app);
	struct Impl;
	std::unique_ptr<Impl> impl_;
};

} // namespace ed::plugins
