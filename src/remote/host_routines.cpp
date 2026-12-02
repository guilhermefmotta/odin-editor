#include "remote/host_routines.hpp"

#include "core/files.hpp"
#include "core/ipc.hpp"
#include "core/process.hpp"
#include "daemon/daemon_client.hpp"
#include "daemon/daemon_model.hpp"
#include "inbox/inbox_model.hpp"
#include "remote/server.hpp"

#include <chrono>
#include <thread>

namespace ed::remote {

namespace {

namespace fs = std::filesystem;

Json state_or_null() {
	std::string error;
	const auto state = daemon::service_call("state", Json::object(), error);
	return state ? *state : Json();
}

Json status() {
	const Json state = state_or_null();
	Json out = Json::object({ { "running", !state.is_null() } });
	if (!state.is_null()) out.set("state", state);
	return out;
}

std::optional<Json> handle(const std::string& method, const Json& params, Error& error) {
	if (method == "daemon/status") return status();
	if (method == "daemon/start") {
		if (!daemon::service_running()) {
			std::error_code ec;
			fs::create_directories(daemon::log_file().parent_path(), ec);
			const std::string exe = files::generic(files::executable_path());
			// detached (its own session): it outlives this connection and the transport's hang-up;
			// no desktop notifications on a host (the editor shows them for what comes back)
#ifdef _WIN32
			const std::vector<std::string> argv = { exe, "--daemon" };
#else
			const std::vector<std::string> argv = { "env", "ODIN_NO_NOTIFY=1", "CUSTOM_EDITOR_NO_NOTIFY=1", exe, "--daemon" };
#endif
			const long long pid = Process::spawn_detached(argv, files::home(), daemon::log_file(), ipc::session_env_names());
			if (pid == 0) {
				error = { "EIO", "cannot start the routines service on this host" };
				return std::nullopt;
			}
			for (int i = 0; i < 60 && !daemon::service_running(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
		}
		const Json s = status();
		if (!s["running"].as_bool()) {
			error = { "EIO", "the routines service did not answer (see " + files::generic(daemon::log_file()) + " on the host)" };
			return std::nullopt;
		}
		return s;
	}
	if (method == "daemon/stop") {
		std::string e;
		daemon::service_call("stop", Json::object(), e);
		for (int i = 0; i < 30 && daemon::service_running(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
		return Json::object();
	}
	if (method == "daemon/call") {
		// what the editor may ask of the host's service (stopping it is daemon/stop)
		static const char* const allowed[] = { "state", "ping", "signal", "run_now", "reload", "pause", "resume", "answer" };
		const std::string m = params["method"].as_string();
		bool ok = false;
		for (const char* a : allowed) ok = ok || m == a;
		if (!ok) {
			error = { "BADREQ", "not a routines service method: " + m };
			return std::nullopt;
		}
		std::string e;
		auto result = daemon::service_call(m, params["params"].is_object() ? params["params"] : Json::object(), e);
		if (!result) {
			error = { "ENOENT", e.empty() ? std::string("the routines service does not run on this host") : e };
			return std::nullopt;
		}
		return result;
	}
	if (method == "daemon/projects") {
		Json roots = Json::array();
		for (const Json& r : params["roots"].items())
			if (r.is_string() && !r.as_string().empty()) roots.push(r);
		const std::string text = Json::object({ { "roots", std::move(roots) } }).dump();
		std::string before;
		files::read(daemon::projects_file(), before);
		if (before != text) {
			std::error_code ec;
			fs::create_directories(daemon::projects_file().parent_path(), ec);
			files::write(daemon::projects_file(), text);
			std::string e;
			daemon::service_call("reload", Json::object(), e); // a running service reads them again
		}
		return Json::object();
	}
	if (method == "daemon/inbox.take") {
		// the service's items kept while no editor was connected: they move to the editor's inbox
		const fs::path file = files::config_dir() / "inbox.json";
		inbox::Store store;
		store.load(file);
		Json items = Json::array();
		std::vector<std::string> taken;
		for (const inbox::Item& it : store.items()) {
			items.push(inbox::to_json(it));
			taken.push_back(it.id);
		}
		for (const std::string& id : taken) store.remove(id);
		if (!taken.empty()) store.save(file);
		return Json::object({ { "items", std::move(items) } });
	}
	error = { "UNSUPPORTED", "unknown method " + method };
	return std::nullopt;
}

} // namespace

void install_host_routines() { set_daemon_handler(&handle); }

} // namespace ed::remote
