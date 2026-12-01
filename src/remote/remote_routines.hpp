// Routines on the host (docs/remote.md, "Routines on the host"), the window's side: the host's own
// routines service (remote/host_routines, the server's daemon/* methods) started and driven over the
// connection, so the routines of a remote folder go on with this computer off. Per host and opt-in
// ("Remote: Run Routines on This Host", kept in <config>/remote/routines/<host>.json). While the
// window is connected, what the service produces comes back to this editor's inbox (and its
// notifications), tagged with the host; an approval answered here goes back to the host's service;
// the signals only the editor sees (pipelines it watches, builds, saves) are forwarded. Items the
// service kept while nobody was connected are taken when the window connects again.
#pragma once

#include "core/json.hpp"
#include "remote/target.hpp"

#include <functional>
#include <memory>
#include <string>

namespace ed {

class EditorApp;
class RemoteUi;

class RemoteRoutines {
public:
	RemoteRoutines(EditorApp& app, RemoteUi& ui);
	~RemoteRoutines();
	void init();
	void shutdown();

	// the window's target connected / its workspace changed: the service there told the folder,
	// started when the host's routines are on, the items it kept taken
	void connected(const remote::Target& target);
	void workspace_changed();

	// routines run on that host (its switch)
	static bool on_for(const std::string& key);
	static void set_on(const std::string& key, bool on);
	// an inbox item that came from a host's service: the answer goes back there
	static void answer(const std::string& key, const std::string& id, const std::string& choice, bool declined);
	// a request of a host's service to "the editor" (inbox_add / inbox_remove / daemon_event):
	// `params` mapped (the item tagged with its host, its folder as a URI); false when not one
	static bool accept(const remote::Target& target, const std::string& method, Json& params);

	// tests (EDITOR_RUN remote:routines:<on|off|status>)
	void command(const std::string& what);

private:
	void call(const std::string& method, Json params, std::function<void(bool ok, const Json& result, const std::string& error)> done);
	void tell_folder();
	void take_items();
	void pick_and_run();

	EditorApp& app_;
	RemoteUi& ui_;
	int signal_id_ = 0;
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace ed
