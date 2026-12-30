#include "plugins/host_client.hpp"

#include "account/http.hpp"
#include "account/secure_store.hpp"
#include "app/editor_app.hpp"
#include "app/status_bar.hpp"
#include "assistant/assistant_model.hpp"
#include "core/command_registry.hpp"
#include "core/config.hpp"
#include "core/contrib.hpp"
#include "core/files.hpp"
#include "core/process.hpp"
#include "core/raven.hpp"
#include "core/signals.hpp"
#include "core/toast.hpp"
#include "editor/document.hpp"
#include "editor/document_manager.hpp"
#include "features/text_search.hpp"
#include "inbox/inbox.hpp"
#include "plugins/host_protocol.hpp"
#include "plugins/host_ui.hpp"
#include "plugins/manifest.hpp"
#include "plugins/plugin_store.hpp"
#include "plugins/remote_workspace.hpp"
#include "remote/host.hpp"
#include "remote/remote_plugins.hpp"
#include "remote/routing.hpp"
#include "remote/target.hpp"
#include "workspace/file_index.hpp"
#include "workspace/workspace.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <format>
#include <map>
#include <mutex>
#include <set>

namespace ed::plugins {

namespace {

using SteadyClock = std::chrono::steady_clock;

constexpr size_t kMaxRead = 16u << 20;   // workspace.read
constexpr size_t kMaxOutput = 4u << 20;  // process.spawn's stdout / stderr each

int64_t now_seconds() { return static_cast<int64_t>(std::time(nullptr)); }

int env_int(const char* name, int fallback) {
	const char* v = std::getenv(name);
	if (!v || !*v) return fallback;
	const int n = std::atoi(v);
	return n > 0 ? n : fallback;
}

bool automated() { return std::getenv("EDITOR_FRAMES") != nullptr; }

fs::path u8path(std::string_view s) { return fs::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size())); }

// "k=v;k=v" (EDITOR_RUN's lists are split on commas)
Json kv_args(std::string_view text) {
	Json out = Json::object();
	while (!text.empty()) {
		const size_t semi = text.find(';');
		const std::string_view item = text.substr(0, semi);
		text = semi == std::string_view::npos ? std::string_view() : text.substr(semi + 1);
		const size_t eq = item.find('=');
		if (eq == std::string_view::npos) continue;
		out.set(std::string(item.substr(0, eq)), Json(std::string(item.substr(eq + 1))));
	}
	return out;
}

Json pos_json(TextPos p) { return Json::object({ { "line", p.line + 1 }, { "column", p.column + 1 } }); }
TextPos pos_of(const Json& j) { return TextPos{ std::max(0, j["line"].as_int(1) - 1), std::max(0, j["column"].as_int(1) - 1) }; }

// an item's text: plain, one line, not too long
std::string one_line(std::string_view text, size_t max) {
	std::string out;
	for (char c : text) out += (c == '\n' || c == '\r' || c == '\t') ? ' ' : c;
	if (out.size() > max) {
		size_t cut = max;
		while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xC0) == 0x80) --cut;
		out = out.substr(0, cut) + "\xE2\x80\xA6";
	}
	return out;
}

// commands no plugin runs, whatever it was granted: they answer Odin's own questions (a bot's
// permission prompt, the assistant's cards), manage plugins, or lose work without asking
bool for_the_user_only(const Command& c) {
	for (std::string_view prefix : { "plugins.", "assistant.", "ai.allow", "ai.deny" })
		if (std::string_view(c.id).starts_with(prefix)) return true;
	return assistant::dangerous_command(c.id, c.title);
}

// a path as the plugin sees it: the remote's own for a remote one
std::string plugin_path(const std::string& path) { return remote::is_remote_path(u8path(path)) ? remote::host_path(u8path(path)) : path; }

constexpr const char* kNotConnected = "the workspace's remote is not connected";
constexpr const char* kGaveUp = "the plugin host kept crashing (3 restarts in 5 minutes)";

} // namespace

struct HostClient::Impl {
	explicit Impl(EditorApp& a) : app(a), ui(a) { ui.set_log(&log); }

	EditorApp& app;
	HostUi ui;
	LogModel log;

	// the host process
	struct Pipe {
		std::mutex mutex;
		std::string out, err;
	};
	std::unique_ptr<Process> proc;            // on this computer
	std::shared_ptr<remote::Host> machine;    // the remote it runs on (null: this computer)
	std::shared_ptr<PluginTransport> link;    // its pipes there, null while it is installed and started
	bool link_live = false;                   // on its way, or running there
	std::string outbox;                       // what waits for `link`
	int generation = 0;
	bool ready = false, stopping = false, disabled = false;
	long long pid = 0;
	CrashWindow crashes;
	long long next_id = 1;
	struct Pending {
		std::function<void(bool, const Json&)> done;
		std::string method;
	};
	std::map<long long, Pending> pending;
	long long ping_id = 0;
	SteadyClock::time_point ping_sent{};
	Timer watchdog, restart_timer, dev_timer;

	// the plugins
	struct Plugin {
		LoadSpec spec;
		std::string state = "loading";
		std::string detail;
		std::optional<Program> program; // a native one: not in the host
		std::string dir_there;          // its folder on the remote it runs on
		int program_crashes = 0;
		// while it loads: what waits for it (command.invoke), the events it missed
		std::vector<std::function<void(const std::string& error)>> waiting;
		std::vector<Json> events;
	};
	std::map<std::string, Plugin> plugins;
	std::map<std::string, std::string> command_owner; // command -> the plugin that registered it (loaded now)
	std::set<std::string> registered;                 // commands this module added to the registry (not declared in a manifest)
	std::map<std::string, Handler> handlers;
	std::vector<std::function<void(const std::string&, const std::string&)>> failed_listeners;
	std::vector<std::function<void(const std::string&)>> forget_listeners;
	std::vector<std::function<void()>> state_listeners;
	std::function<void(const Installed&)> dev_apply;
	int signal_listener = -1;

	// <config>/plugins/state.json, read again when it changes
	fs::file_time_type state_time{};
	std::string state_text;

	// --plugin-dev: folders loaded from source, again when one of their files changes
	struct Dev {
		fs::path folder;
		std::string id;
		std::map<std::string, std::pair<long long, uintmax_t>> snapshot;
		bool dirty = false;
	};
	std::vector<Dev> devs;

	// ---------------------------------------------------------------- the log

	void add_log(const std::string& plugin, const std::string& level, std::string text) {
		while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
		if (text.empty()) return;
		if (automated()) std::fprintf(stderr, "[plugin-log] %s %s: %s\n", plugin.empty() ? "host" : plugin.c_str(), level.c_str(), text.c_str());
		log.lines.push_back(LogLine{ plugin, level, std::move(text), now_seconds() });
		while (log.lines.size() > LogModel::kMaxLines) log.lines.pop_front();
		ui.refresh_log();
	}

	void sync_states() {
		log.plugins.clear();
		for (const auto& [id, p] : plugins)
			log.plugins.push_back(LogPlugin{ id, p.spec.name.empty() ? id : p.spec.name, p.spec.version, p.state, p.detail, p.spec.source == "dev" });
		if (disabled) log.host_state = "stopped: it kept crashing, 3 restarts in 5 minutes (Restart Host to try again)";
		else if (link_live) log.host_state = std::format("{} on {}", ready ? "running" : "starting", machine ? machine->target().label() : std::string("the remote"));
		else if (proc && proc->running()) log.host_state = std::format("running (pid {}){}", pid, ready ? "" : ", starting");
		else log.host_state = "not running";
		ui.refresh_log();
		for (const auto& l : state_listeners) l();
	}

	std::string display_name(const std::string& id) const {
		const auto it = plugins.find(id);
		return it == plugins.end() || it->second.spec.name.empty() ? id : it->second.spec.name;
	}

	// ---------------------------------------------------------------- the process

	static fs::path host_path() {
		if (const char* env = std::getenv("ODIN_PLUGIN_HOST"); env && *env) return u8path(env);
#ifdef _WIN32
		return files::executable_dir() / "odin-plugin-host.exe";
#else
		return files::executable_dir() / "odin-plugin-host";
#endif
	}

	bool running() const { return link_live || (proc && proc->running()); }

	bool start() {
		if (running()) return true;
		if (disabled) return false;
		if (machine) return start_there();
		const fs::path path = host_path();
		std::error_code ec;
		if (!fs::exists(path, ec)) {
			add_log("", "error", "odin-plugin-host is missing (looked for " + files::generic(path) + "): code plugins cannot run");
			sync_states();
			return false;
		}
		const int gen = ++generation;
		auto pipe = std::make_shared<Pipe>();
		ready = false;
		stopping = false;
		ping_id = 0;
		Impl* self = this;
		auto split = [](std::string& buffer, std::string_view chunk) {
			buffer.append(chunk);
			std::vector<std::string> lines;
			size_t start = 0;
			for (size_t nl = buffer.find('\n'); nl != std::string::npos; nl = buffer.find('\n', start)) {
				lines.emplace_back(buffer.substr(start, nl - start));
				start = nl + 1;
			}
			buffer.erase(0, start);
			return lines;
		};
		proc = Process::spawn({ files::generic(path) }, files::config_dir(),
			[self, gen, pipe, split](std::string_view chunk) {
				std::vector<std::string> lines;
				{
					std::lock_guard<std::mutex> lock(pipe->mutex);
					lines = split(pipe->out, chunk);
				}
				if (!lines.empty()) post_ui([self, gen, lines = std::move(lines)] { self->on_lines(gen, lines); });
			},
			[self, gen](int code) { post_ui([self, gen, code] { self->on_exit(gen, code); }); }, {},
			[self, gen, pipe, split](std::string_view chunk) {
				std::vector<std::string> lines;
				{
					std::lock_guard<std::mutex> lock(pipe->mutex);
					lines = split(pipe->err, chunk);
				}
				if (!lines.empty())
					post_ui([self, gen, lines = std::move(lines)] {
						if (gen != self->generation) return;
						for (const std::string& l : lines) self->add_log("", "warn", l);
					});
			});
		if (!proc || !proc->running()) {
			proc.reset();
			add_log("", "error", "odin-plugin-host did not start (" + files::generic(path) + ")");
			sync_states();
			return false;
		}
		pid = proc->pid();
		add_log("", "info", std::format("plugin host started (pid {})", pid));
		const double every = 2.0;
		watchdog.start(every, true, [this] { watch(); });
		sync_states();
		return true;
	}

	// odin-plugin-host on the workspace's remote: installed there when missing, so it comes later; what is
	// sent meanwhile waits in `outbox`
	bool start_there() {
		if (!machine->connected()) return false;
		const int gen = ++generation;
		ready = false;
		stopping = false;
		ping_id = 0;
		pid = 0;
		link.reset();
		link_live = true;
		outbox.clear();
		Impl* self = this;
		struct Lines {
			std::mutex mutex;
			std::string out, err;
		};
		auto buffers = std::make_shared<Lines>();
		auto split = [buffers](std::string& buffer, std::string_view chunk) {
			std::lock_guard<std::mutex> lock(buffers->mutex);
			buffer.append(chunk);
			std::vector<std::string> lines;
			size_t start = 0;
			for (size_t nl = buffer.find('\n'); nl != std::string::npos; nl = buffer.find('\n', start)) {
				lines.emplace_back(buffer.substr(start, nl - start));
				start = nl + 1;
			}
			buffer.erase(0, start);
			return lines;
		};
		TransportCallbacks cb;
		cb.on_stdout = [self, gen, buffers, split](std::string_view chunk) {
			std::vector<std::string> lines = split(buffers->out, chunk);
			if (!lines.empty()) post_ui([self, gen, lines = std::move(lines)] { self->on_lines(gen, lines); });
		};
		cb.on_stderr = [self, gen, buffers, split](std::string_view chunk) {
			std::vector<std::string> lines = split(buffers->err, chunk);
			if (!lines.empty())
				post_ui([self, gen, lines = std::move(lines)] {
					if (gen != self->generation) return;
					for (const std::string& l : lines) self->add_log("", "warn", l);
				});
		};
		cb.on_exit = [self, gen](int code) { post_ui([self, gen, code] { self->on_exit(gen, code); }); };
		add_log("", "info", "starting the plugin host on " + machine->target().label());
		remote::start_plugin_host(machine, std::move(cb), [self, gen](remote::Result<std::shared_ptr<PluginTransport>> started) {
			post_ui([self, gen, started = std::move(started)] {
				if (gen != self->generation) { // stopped meanwhile
					if (started.ok() && started.value) started.value->kill();
					return;
				}
				if (!started.ok()) {
					self->link_live = false;
					self->watchdog.cancel();
					self->no_host("the plugin host does not run on " + self->machine->target().label() + ": " + started.error->message);
					return;
				}
				self->link = started.value;
				if (!self->outbox.empty()) self->link->write(std::exchange(self->outbox, {}));
				self->sync_states();
			});
		});
		watchdog.start(2.0, true, [this] { watch(); });
		sync_states();
		return true;
	}

	// there is no host to run in: every Lua plugin says why, once
	void no_host(const std::string& why) {
		add_log("", "error", why);
		for (auto& [id, p] : plugins) {
			if (p.program) continue;
			p.state = "failed";
			p.detail = why;
		}
		fail_pending(why);
		std::vector<std::string> ids;
		for (const auto& [id, p] : plugins)
			if (!p.program) ids.push_back(id);
		for (const std::string& id : ids) {
			forget_contributions(id);
			let_go(id, why);
		}
		sync_states();
		app.toast().show(Toast::Kind::Error, "Plugins do not run: " + why, "Plugin Log", [this] { ui.open_log(); }, 8.0);
	}

	void send(const Json& message) {
		const std::string line = message.dump() + "\n";
		if (link) link->write(line);
		else if (link_live) outbox += line;
		else if (proc) proc->write(line);
	}

	long long request(std::string_view method, Json params, std::function<void(bool, const Json&)> done) {
		const long long id = next_id++;
		pending[id] = Pending{ std::move(done), std::string(method) };
		send(rpc_request(id, method, std::move(params)));
		return id;
	}

	void stop(bool kill) {
		if (!proc && !link_live) return;
		stopping = true;
		watchdog.cancel();
		if (link_live) {
			if (!kill && link) send(rpc_request(next_id++, "host.shutdown", Json::object()));
			if (link) link->kill();
			link.reset();
			link_live = false;
			outbox.clear();
		} else if (kill) proc->kill();
		else {
			send(rpc_request(next_id++, "host.shutdown", Json::object()));
			proc->terminate();
		}
		proc.reset();
		++generation; // what the old one still says is not heard
		fail_pending("the plugin host stopped");
		ready = false;
	}

	void fail_pending(const std::string& why) {
		auto old = std::move(pending);
		pending.clear();
		for (auto& [id, p] : old)
			if (p.done) p.done(false, Json(why));
	}

	// the host answers its pings: one unanswered for long means it hangs (a plugin stuck in C code)
	void watch() {
		if (!running() || (link_live && !ready)) return; // (it is being installed on the remote)
		const int timeout_ms = env_int("ODIN_PLUGIN_HOST_TIMEOUT_MS", 10000);
		const auto now = SteadyClock::now();
		if (ping_id) {
			if (now - ping_sent > std::chrono::milliseconds(timeout_ms)) {
				add_log("", "error", std::format("the plugin host stopped answering for {} s: stopped, it starts again", timeout_ms / 1000));
				ping_id = 0;
				if (link) link->kill();
				else if (proc) proc->kill(); // on_exit counts it as a crash and restarts it
			}
			return;
		}
		if (std::none_of(plugins.begin(), plugins.end(), [](const auto& p) { return !p.second.program; })) return;
		ping_sent = now;
		ping_id = request("host.ping", Json::object(), [this](bool, const Json&) { ping_id = 0; });
	}

	void on_lines(int gen, const std::vector<std::string>& lines) {
		for (const std::string& line : lines) {
			if (gen != generation) return;
			if (line.empty()) continue;
			const auto m = Json::parse(line);
			if (!m || !m->is_object()) {
				add_log("", "warn", "not JSON from the plugin host: " + line.substr(0, 200));
				continue;
			}
			handle(*m);
		}
	}

	void on_exit(int gen, int code) {
		if (gen != generation) return;
		proc.reset();
		link.reset();
		link_live = false;
		watchdog.cancel();
		ready = false;
		fail_pending("the plugin host stopped");
		if (stopping) return;
		if (machine && !machine->connected()) { // no crash of the host's: the plugin manager loads them again when it is back
			no_host(kNotConnected);
			return;
		}
		add_log("", "error", std::format("the plugin host exited unexpectedly (code {})", code));
		for (auto& [id, p] : plugins) {
			if (p.program) continue;
			forget_contributions(id);
			if (p.state != "failed") p.state = "loading"; // one that failed stays off until it is loaded again
		}
		// a plugin stuck in one call: the host named it (plugin.failed) and ended; the others are not to blame
		if (code != kExitPluginHung && crashes.crashed()) {
			disabled = true;
			std::vector<std::string> ids;
			for (auto& [id, p] : plugins) {
				if (p.program) continue;
				p.state = "stopped";
				p.detail = kGaveUp;
				ids.push_back(id);
			}
			add_log("", "error", std::string("plugins are off: ") + kGaveUp + " (Plugins: Restart Plugin Host to try again)");
			sync_states();
			app.toast().show(Toast::Kind::Error, std::string("Plugins stopped: ") + kGaveUp, "Plugin Log", [this] { ui.open_log(); }, 10.0);
			for (const std::string& id : ids) {
				let_go(id, kGaveUp);
				for (auto& l : failed_listeners) l(id, kGaveUp);
			}
			return;
		}
		// said once, not at every restart
		if (code != kExitPluginHung && crashes.recent() == 1)
			app.toast().show(Toast::Kind::Info, "The plugin host stopped unexpectedly: it starts again with its plugins", "Plugin Log", [this] { ui.open_log(); });
		sync_states();
		restart_timer.start(0.5, false, [this] { reload_all(false); });
	}

	void reload_all(bool failed_too = true) {
		if (!start()) return;
		std::vector<LoadSpec> specs;
		for (const auto& [id, p] : plugins)
			if ((failed_too || p.state != "failed") && !p.spec.dir.empty() && !p.program) specs.push_back(p.spec);
		for (LoadSpec& s : specs) load(std::move(s), {});
	}

	// ---------------------------------------------------------------- messages

	void handle(const Json& m) {
		const std::string& method = m["method"].as_string();
		if (method.empty()) {
			const long long id = static_cast<long long>(m["id"].as_number(-1));
			auto it = pending.find(id);
			if (it == pending.end()) return;
			Pending p = std::move(it->second);
			pending.erase(it);
			if (!p.done) return;
			if (m.has("error")) {
				const Json& e = m["error"];
				p.done(false, Json(e.is_object() ? e["message"].as_string_or("failed") : e.as_string_or("failed")));
			} else {
				p.done(true, m["result"]);
			}
			return;
		}
		const Json& params = m["params"];
		if (m.has("id") && !m["id"].is_null()) {
			host_request(method, params, m["id"]);
			return;
		}
		if (method == "host.ready") {
			ready = true;
			add_log("", "info", std::format("plugin host ready: {} (plugin API {})", params["runtime"].as_string_or("Lua"), params["api"].as_int(1)));
			sync_states();
		} else if (method == "log.write") {
			const std::string plugin = params["plugin"].as_string();
			if (plugins.count(plugin)) add_log(plugin, params["level"].as_string_or("info"), params["message"].as_string());
		} else if (method == "plugin.failed") {
			plugin_failed(params["plugin"].as_string(), params["reason"].as_string_or("it failed"));
		} else {
			host_request(method, params, Json());
		}
	}

	void host_request(const std::string& method, const Json& params, const Json& id) {
		const std::string plugin = params["plugin"].as_string();
		route(plugin, method, params, make_reply(plugin, method, id), make_reply(plugin, method, id, kErrDenied));
	}

	// a reply to the host's request `id` (null: a notification, nobody to answer; errors go to the log)
	Reply make_reply(const std::string& plugin, const std::string& method, const Json& id, int error_code = kErrFailed) {
		const int gen = generation;
		return [this, gen, id, plugin, method, error_code](bool ok, Json value) {
			post_ui([this, gen, id, plugin, method, error_code, ok, value = std::move(value)] {
				if (gen != generation) return;
				if (id.is_null()) {
					if (!ok && error_code != kErrDenied) add_log(plugin, "error", method + ": " + (value.is_string() ? value.as_string() : value.dump()));
					return;
				}
				send(ok ? rpc_result(id, value) : rpc_error(id, error_code, value.is_string() ? value.as_string() : value.dump()));
			});
		};
	}

	struct Grants {
		bool ok = false;
		std::vector<std::string> granted;
		std::string why;
	};

	Grants grants_of(const std::string& plugin) {
		Grants g;
		const auto it = plugins.find(plugin);
		if (it == plugins.end()) {
			g.why = "plugin " + plugin + " is not loaded";
			return g;
		}
		if (it->second.spec.source == "dev") {
			g.ok = true;
			g.granted = it->second.spec.granted;
			return g;
		}
		// the authority: what the user granted (state.json), read again when it changes
		const fs::path file = files::config_dir() / "plugins" / "state.json";
		std::error_code ec;
		const auto t = fs::last_write_time(file, ec);
		if (ec) {
			state_text.clear();
		} else if (t != state_time) {
			state_time = t;
			if (!files::read(file, state_text)) state_text.clear();
		}
		const Grant grant = read_grant(state_text, plugin);
		if (!grant.found) g.why = "plugin " + plugin + " is not installed";
		else if (!grant.enabled) g.why = "plugin " + plugin + " is disabled";
		else {
			g.ok = true;
			g.granted = grant.granted;
		}
		return g;
	}

	// a folder of the workspace is on a remote: workspace.* goes through the Hosts (plugins/remote_workspace)
	bool remote_workspace() const {
		for (const WorkspaceRoot& r : app.workspace().roots().list())
			if (files::is_remote(r.path)) return true;
		return false;
	}

	std::shared_ptr<WorkspaceScope> remote_scope(const std::string& plugin, std::vector<std::string> granted) const {
		auto s = std::make_shared<WorkspaceScope>();
		for (const WorkspaceRoot& r : app.workspace().roots().list()) s->roots.push_back(r.path);
		s->remote = !s->roots.empty() && files::is_remote(s->roots.front());
		if (const auto it = plugins.find(plugin); it != plugins.end())
			s->plugin_dir = s->remote ? it->second.dir_there : files::generic(it->second.spec.dir);
		s->granted = std::move(granted);
		return s;
	}

	// a document's file, for the permission to read / change it ("" allowed)
	std::string document_error(const std::string& plugin, const Document& doc, const std::vector<std::string>& granted, bool write) {
		if (!remote::is_remote_path(doc.path())) return check_path(files::generic(doc.path()), scope_of(plugin), granted, write);
		if (has(granted, "fs:any")) return {};
		if (!has(granted, "fs:workspace")) return "permission fs:workspace needed";
		const ResolvedPath p = resolve_plugin_path(*remote_scope(plugin, granted), files::generic(doc.path()));
		return p.error.empty() && p.inside ? std::string() : "outside the workspace's folders (fs:any needed)";
	}

	PathScope scope_of(const std::string& plugin) const {
		PathScope s;
		for (const WorkspaceRoot& r : app.workspace().roots().list())
			if (!files::is_remote(r.path)) s.roots.push_back(r.path); // (a remote one: remote_scope)
		if (const auto it = plugins.find(plugin); it != plugins.end()) s.plugin_dir = it->second.spec.dir;
		return s;
	}

	// the text of a document is its file's: the same permission as reading it (an untitled one too: fs:workspace)
	bool may_read(const std::string& plugin, const Document& doc) {
		const Grants g = grants_of(plugin);
		if (!g.ok) return false;
		if (doc.untitled()) return has(g.granted, "fs:workspace") || has(g.granted, "fs:any");
		return document_error(plugin, doc, g.granted, false).empty();
	}

	// a plugin's request: checked against its grants, then answered by its handler; `denied` answers a
	// refusal (already in the log)
	void route(const std::string& plugin, const std::string& method, const Json& in, Reply reply, const Reply& denied) {
		const Grants g = grants_of(plugin);
		if (!g.ok) {
			reply(false, Json(g.why));
			return;
		}
		Json params = in;
		params.set("plugin", plugin); // who asks is what the check reads
		// a path shown in the workspace ("api/src/x.go" in a multi-root one) made absolute first
		if (const std::string& path = in["path"].as_string(); !path.empty() && u8path(path).is_relative() && app.workspace().has_folder())
			params.set("path", files::generic(app.workspace().absolute(path)));
		if (method.starts_with("workspace.") && remote_workspace()) {
			const bool served = serve_workspace(remote_scope(plugin, g.granted), method, params, [this, plugin, method, reply, denied](RpcResult r) {
				if (r.ok()) return reply(true, std::move(r.result));
				if (r.error->code != kRpcDenied) return reply(false, Json(r.error->message));
				post_ui([this, plugin, method, denied, why = r.error->message] {
					add_log(plugin, "error", method + " denied: " + why);
					denied(false, Json(why));
				});
			});
			if (served) return;
		}
		const PathScope scope = scope_of(plugin);
		if (const std::string why = check_request(method, params, g.granted, &scope); !why.empty()) {
			add_log(plugin, "error", method + " denied: " + why);
			denied(false, Json("permission denied: " + why));
			return;
		}
		// what was checked is what the handler opens: "link/../x" folded as check_path folded it (the
		// system would follow the link first and land somewhere else)
		if (const std::string& path = params["path"].as_string(); !path.empty())
			if (const auto resolved = resolve_path(path, scope)) params.set("path", files::generic(*resolved));
		const auto h = handlers.find(method);
		if (h == handlers.end()) {
			reply(false, Json(method + " is not available yet"));
			return;
		}
		h->second(plugin, params, std::move(reply));
	}

	// ---------------------------------------------------------------- plugins

	void forget_contributions(const std::string& id) {
		for (auto it = command_owner.begin(); it != command_owner.end();) {
			if (it->second != id) {
				++it;
				continue;
			}
			// a declared one stays in the palette (the plugin manager's: running it starts the plugin)
			if (registered.erase(it->first)) app.commands().remove(it->first);
			it = command_owner.erase(it);
		}
		ui.forget(id);
		contrib::registry().remove_owner(id);
		for (const auto& l : forget_listeners) l(id);
	}

	// what waited for a plugin to load, answered ("" it is loaded)
	void let_go(const std::string& id, const std::string& error) {
		const auto it = plugins.find(id);
		if (it == plugins.end()) return;
		const auto waiting = std::exchange(it->second.waiting, {});
		const auto events = std::exchange(it->second.events, {});
		if (error.empty())
			for (const Json& e : events) send_event_to(id, e["kind"].as_string(), e["data"]);
		for (const auto& w : waiting) w(error);
	}

	void send_event_to(const std::string& id, const std::string& kind, const Json& data) {
		const auto it = plugins.find(id);
		if (it == plugins.end()) return;
		if (it->second.program) it->second.program->event(kind, data);
		else send(rpc_notification("event", Json::object({ { "id", id }, { "kind", kind }, { "data", data } })));
	}

	// an event to the plugins `wants` takes (every one when empty); kept for the ones that are loading
	void deliver(const std::string& kind, const Json& data, const std::function<bool(const std::string& id)>& wants) {
		for (auto& [id, p] : plugins) {
			if ((!p.program && !running()) || (p.state != "loaded" && p.state != "loading") || (wants && !wants(id))) continue;
			if (p.state == "loaded") send_event_to(id, kind, data);
			else if (p.events.size() < 50) p.events.push_back(Json::object({ { "kind", kind }, { "data", data } }));
		}
	}

	bool may(const std::string& plugin, std::string_view permission) {
		const Grants g = grants_of(plugin);
		return g.ok && has(g.granted, permission);
	}

	// the bus's signals a plugin may hear (host_client.hpp)
	void on_signal(const signals::Signal& s) {
		if (plugins.empty() || s.kind == signals::kActivityChanged) return;
		Json data = Json::object();
		if (s.kind == signals::kConfigChanged) {
			const std::string section = s.get("config.section");
			if (!section.starts_with("plugins.")) return;
			const std::string id = section.substr(8), key = s.get("config.key");
			data.set("key", key);
			data.set("value", app.config().plugin_settings(id)[key]);
			deliver(s.kind, data, [&](const std::string& to) { return to == id; });
			return;
		}
		if (!s.dir.empty()) data.set("dir", plugin_path(s.dir));
		for (const auto& [k, v] : s.vars) data.set(k, k == "file.path" ? plugin_path(v) : v);
		if (const std::string path = s.get("file.path"); !path.empty()) data.set("path", plugin_path(path));
		if (s.kind.starts_with("session_")) deliver(s.kind, data, [this](const std::string& id) { return may(id, "ai:sessions"); });
		else deliver(s.kind, data, {});
	}

	// whose command it is ("" the editor's): the one that registered it, or declares it
	std::string owner_of(const std::string& command) const {
		if (const auto it = command_owner.find(command); it != command_owner.end()) return it->second;
		for (const auto& [id, p] : plugins)
			for (const LoadSpec::Command& c : p.spec.commands)
				if (c.id == command) return id;
		return {};
	}

	// "" when `plugin` may have `command` run: its own, or another one with the permission `commands`
	std::string command_error(const std::string& plugin, const std::string& command) {
		const std::string owner = owner_of(command);
		if (owner == plugin || (owner.empty() && command_owned_by(command, plugin))) return {};
		if (!may(plugin, "commands")) return "permission commands needed (" + command + " is not a command of the plugin)";
		const Command* c = app.commands().find(command);
		if (c && for_the_user_only(*c)) return command + " is for the user only: a plugin cannot run it";
		return {};
	}

	// ui.status / title / sidebar .set: an item of the contribution registry, the plugin its owner
	void contribute(const std::string& plugin, contrib::Place place, const Json& p, const Reply& reply) {
		Json j = p;
		const std::string id = p["id"].as_string_or("main");
		j.set("id", id);
		if (place == contrib::Place::Sidebar) {
			if (!j["panel"].is_object()) j.set("panel", Json::object({ { "version", 1 }, { "items", p["items"].is_array() ? p["items"] : Json::array() } }));
			if (j["title"].as_string().empty()) j.set("title", display_name(plugin));
		} else {
			const std::string text = one_line(p["text"].as_string(), 60);
			if (text.empty() && p["icon"].as_string().empty()) { // "" hides it
				contrib::registry().remove(plugin, place, id);
				reply(true, Json(true));
				return;
			}
			j.set("text", text);
			const std::string tip = one_line(p["tooltip"].as_string(), 300);
			j.set("tooltip", tip.empty() ? display_name(plugin) : tip + " \xC2\xB7 " + display_name(plugin));
		}
		// an icon is a built-in name, or a file of the plugin's folder
		if (const std::string icon = p["icon"].as_string(); icon.find_first_of("./\\:") != std::string::npos) {
			const fs::path dir = plugins.at(plugin).spec.dir;
			std::error_code ec;
			const fs::path file = fs::weakly_canonical(dir / u8path(icon), ec);
			if (!safe_relative(icon) || ec || !files::generic(file).starts_with(files::generic(fs::weakly_canonical(dir, ec)) + "/")) {
				reply(false, Json("icon: a built-in name, or a file of the plugin's folder"));
				return;
			}
			j.set("icon", files::generic(file));
		}
		std::vector<std::string> runs = { j["command"].as_string() };
		for (const Json& item : j["panel"]["items"].items()) runs.push_back(item["command"].as_string());
		for (const std::string& command : runs) {
			if (command.empty()) continue;
			if (const std::string why = command_error(plugin, command); !why.empty()) {
				reply(false, Json("permission denied: " + why));
				return;
			}
		}
		contrib::Item item;
		std::string error;
		if (!contrib::from_json(plugin, place, j, item, error) || !contrib::registry().set(std::move(item), &error)) {
			reply(false, Json(error));
			return;
		}
		reply(true, Json(true));
	}

	void plugin_failed(const std::string& id, const std::string& reason) {
		auto it = plugins.find(id);
		if (it == plugins.end()) return;
		it->second.state = "failed";
		it->second.detail = reason;
		forget_contributions(id);
		let_go(id, "it stopped: " + reason);
		add_log(id, "error", "stopped: " + reason);
		sync_states();
		app.toast().show(Toast::Kind::Error, std::format("Plugin {} stopped: {}", display_name(id), reason), "Plugin Log", [this] { ui.open_log(); }, 8.0);
		for (auto& l : failed_listeners) l(id, reason);
	}

	Json settings_of(const std::string& id) {
		Json s = Json::object();
		const auto it = plugins.find(id);
		if (it != plugins.end() && it->second.spec.settings.is_object()) s = it->second.spec.settings;
		// what the user set ([plugins.<id>], Settings › Plugins) over the manifest's defaults
		const Json values = app.config().plugin_settings(id);
		for (const auto& [k, v] : values.members()) s.set(k, v);
		return s;
	}

	void load(LoadSpec spec, std::function<void(bool, const std::string&)> done) {
		const std::string id = spec.id;
		forget_contributions(id);
		Plugin& p = plugins[id];
		p.spec = spec;
		p.state = "loading";
		p.detail.clear();
		p.program.reset();
		p.dir_there.clear();
		sync_states();
		if (!start()) {
			p.state = "failed";
			p.detail = machine ? std::string(kNotConnected) : disabled ? std::string("plugins are off: ") + kGaveUp : "the plugin host cannot start (odin-plugin-host is missing beside Odin, or does not run)";
			const std::string why = p.detail;
			let_go(id, why);
			sync_states();
			if (done) done(false, why);
			return;
		}
		std::vector<std::string> granted = spec.granted;
		if (spec.source != "dev") {
			const Grants g = grants_of(id);
			granted = g.granted;
		}
		Json g = Json::array();
		for (const std::string& s : granted) g.push(s);
		Json params = Json::object({ { "id", id }, { "dir", files::generic(spec.dir) }, { "main", spec.main.empty() ? std::string("main.lua") : spec.main },
			{ "granted", std::move(g) }, { "settings", settings_of(id) } });
		if (spec.limits.is_object()) params.set("limits", spec.limits);
		if (!machine) return load_in_host(id, std::move(params), std::move(done));
		// its folder there first (only what changed is sent)
		const int gen = generation;
		remote::stage_plugin(machine, spec.dir, id, spec.version, {}, [this, gen, id, params, done](remote::Result<std::string> staged) {
			post_ui([this, gen, id, params, done, staged = std::move(staged)]() mutable {
				const auto it = plugins.find(id);
				if (gen != generation || it == plugins.end() || it->second.program) return; // stopped meanwhile
				if (!staged.ok()) {
					const std::string why = "its folder cannot be copied to the remote: " + staged.error->message;
					plugin_failed(id, why);
					if (done) done(false, why);
					return;
				}
				it->second.dir_there = staged.value;
				params.set("dir", staged.value);
				load_in_host(id, std::move(params), std::move(done));
			});
		});
	}

	void load_in_host(const std::string& id, Json params, std::function<void(bool, const std::string&)> done) {
		request("plugin.load", std::move(params), [this, id, done](bool ok, const Json& result) {
			auto it = plugins.find(id);
			if (it == plugins.end()) return;
			if (!ok && !running()) return; // the host ended meanwhile: loaded again when it is back
			if (ok) {
				it->second.state = "loaded";
				std::string what;
				for (const Json& c : result["commands"].items()) what += (what.empty() ? "" : ", ") + c.as_string();
				it->second.detail = what.empty() ? std::string() : "commands: " + what;
				add_log(id, "info", "loaded" + (what.empty() ? std::string() : " (" + what + ")"));
			} else {
				const std::string why = result.is_string() ? result.as_string() : result.dump();
				const bool was_failed = it->second.state == "failed";
				it->second.state = "failed";
				it->second.detail = why;
				forget_contributions(id);
				let_go(id, "it did not load: " + why);
				add_log(id, "error", "cannot load: " + why);
				if (!was_failed) // plugin.failed said it
					app.toast().show(Toast::Kind::Error, std::format("Plugin {} did not load: {}", display_name(id), why), "Plugin Log", [this] { ui.open_log(); }, 8.0);
			}
			if (ok) let_go(id, {});
			sync_states();
			if (done) done(ok, ok ? std::string() : (result.is_string() ? result.as_string() : result.dump()));
		});
	}

	void unload(const std::string& id) {
		auto it = plugins.find(id);
		if (it == plugins.end()) return;
		let_go(id, "it was turned off");
		forget_contributions(id);
		const bool in_host = !it->second.program;
		plugins.erase(id);
		if (in_host && running()) request("plugin.unload", Json::object({ { "id", id } }), {});
		add_log(id, "info", "unloaded");
		sync_states();
	}

	void invoke(const std::string& id, const std::string& command, Json args, std::function<void(bool, const Json&)> done) {
		const auto it = plugins.find(id);
		if (it != plugins.end() && it->second.state == "loading") {
			it->second.waiting.push_back([this, id, command, args = std::move(args), done = std::move(done)](const std::string& error) {
				if (error.empty()) invoke(id, command, args, done);
				else if (done) done(false, Json(display_name(id) + ": " + error));
			});
			return;
		}
		if (it == plugins.end() || it->second.state != "loaded" || (!it->second.program && !running())) {
			std::string why = "plugin " + display_name(id) + " is not running";
			if (it != plugins.end() && !it->second.detail.empty()) why += ": " + it->second.detail + ". Restart it in Plugins";
			if (done) done(false, Json(why));
			return;
		}
		ask(id, "command.invoke", Json::object({ { "id", id }, { "command", command }, { "args", args.is_null() ? Json::object() : std::move(args) } }),
			std::move(done));
	}

	// a request to a plugin, wherever its code runs
	void ask(const std::string& id, const std::string& method, Json params, std::function<void(bool, const Json&)> done) {
		if (const auto it = plugins.find(id); it != plugins.end() && it->second.program) it->second.program->request(method, std::move(params), std::move(done));
		else if (running()) request(method, std::move(params), std::move(done));
		else if (done) done(false, Json("the plugin host is not running"));
	}

	// a plugin's command run from the palette, a key, a button (`done` empty), or for a caller
	void run_command(const std::string& id, const std::string& command, const Json& args, std::function<void(Json, std::string)> done) {
		invoke(id, command, args, [this, id, command, done = std::move(done)](bool ok, const Json& value) {
			const std::string why = ok ? std::string() : value.is_string() ? value.as_string() : value.dump();
			if (done) {
				done(ok ? value : Json(), why);
			} else if (ok) {
				if (!value.is_null()) add_log(id, "info", command + " returned " + value.dump());
			} else {
				add_log(id, "error", command + " failed: " + why);
				app.toast().show(Toast::Kind::Error, std::format("{}: {}", display_name(id), why), "Plugin Log", [this] { ui.open_log(); });
			}
		});
	}

	// ---------------------------------------------------------------- --plugin-dev

	std::map<std::string, std::pair<long long, uintmax_t>> snapshot(const fs::path& folder) const {
		std::map<std::string, std::pair<long long, uintmax_t>> out;
		std::error_code ec;
		fs::recursive_directory_iterator it(folder, fs::directory_options::skip_permission_denied, ec), end;
		for (; !ec && it != end && out.size() < 2000; it.increment(ec)) {
			const std::string name = it->path().filename().string();
			if (it->is_directory(ec)) {
				if (name.starts_with(".") || file_index::skipped_dir(name) || it.depth() > 6) it.disable_recursion_pending();
				continue;
			}
			const auto t = it->last_write_time(ec);
			const uintmax_t size = it->file_size(ec);
			out[files::generic(it->path())] = { static_cast<long long>(t.time_since_epoch().count()), size };
		}
		return out;
	}

	void develop(const fs::path& folder) {
		std::error_code ec;
		const fs::path dir = fs::absolute(folder, ec).lexically_normal();
		Dev* d = nullptr;
		for (Dev& existing : devs)
			if (existing.folder == dir) d = &existing;
		if (!d) {
			devs.push_back(Dev{ dir, {}, {}, false });
			d = &devs.back();
		}
		d->snapshot = snapshot(dir);
		d->dirty = false;
		load_dev(*d, false);
		// saving a file of a plugin loads it again (after a quiet half second)
		if (!dev_timer.active())
			dev_timer.start(0.5, true, [this] {
				for (Dev& dv : devs) {
					auto now = snapshot(dv.folder);
					if (now != dv.snapshot) {
						dv.snapshot = std::move(now);
						dv.dirty = true;
					} else if (dv.dirty) {
						dv.dirty = false;
						load_dev(dv, true);
					}
				}
			});
	}

	void reload_devs() {
		for (Dev& d : devs) load_dev(d, true);
	}

	void load_dev(Dev& d, bool again) {
		std::string text;
		ParseResult parsed;
		if (files::read(d.folder / kManifestFile, text)) parsed = parse_manifest(text);
		else parsed.errors.push_back(std::string("no ") + kManifestFile + " in " + files::generic(d.folder));
		const std::string id = parsed.ok() ? parsed.manifest->id : d.id.empty() ? "dev." + std::to_string(&d - devs.data()) : d.id;
		if (!d.id.empty() && d.id != id) unload(d.id);
		d.id = id;
		if (!parsed.ok()) {
			unload(id);
			Plugin& p = plugins[id];
			p.spec.id = id;
			p.spec.name = d.folder.filename().string();
			p.spec.dir = d.folder;
			p.spec.source = "dev";
			p.state = "failed";
			p.detail = parsed.errors.empty() ? std::string("not a plugin") : parsed.errors.front();
			add_log(id, "error", p.detail);
			sync_states();
			return;
		}
		if (again) add_log(id, "info", "a file changed: loading it again");
		for (const std::string& w : parsed.warnings) add_log(id, "warn", w);
		Installed installed;
		installed.manifest = std::move(*parsed.manifest);
		installed.dir = d.folder;
		installed.state.version = installed.manifest.version;
		installed.state.granted = installed.manifest.permissions;
		installed.state.source = "dev";
		if (dev_apply) dev_apply(installed);
	}

	// ---------------------------------------------------------------- the handlers

	void install_handlers();
};

HostClient& HostClient::of(EditorApp& app) {
	static HostClient* client = new HostClient(app); // lives as long as the app
	return *client;
}

HostClient::HostClient(EditorApp& app) : impl_(std::make_unique<Impl>(app)) {}

void HostClient::Impl::install_handlers() {
	auto& h = handlers;
	auto workspace_roots = [this] { return app.workspace().roots(); };

	h["commands.register"] = [this](const std::string& plugin, const Json& p, Reply reply) {
		const std::string command = p["command"].as_string();
		if (!command_owned_by(command, plugin)) {
			reply(false, Json("a command's id starts with the plugin's id: " + command));
			return;
		}
		// "acme.x.y.run" fits both acme.x and acme.x.y: the first one keeps it
		if (const std::string owner = owner_of(command); !owner.empty() && owner != plugin) {
			reply(false, Json(command + " is a command of " + owner));
			return;
		}
		if (app.commands().find(command) && !registered.count(command)) {
			// declared in its manifest: in the palette already, with the manifest's title and keys
			const auto& declared = plugins.at(plugin).spec.commands;
			if (std::none_of(declared.begin(), declared.end(), [&](const LoadSpec::Command& c) { return c.id == command; })) {
				reply(false, Json(command + " is a command of the editor"));
				return;
			}
			command_owner[command] = plugin;
			reply(true, Json(true));
			return;
		}
		command_owner[command] = plugin;
		registered.insert(command);
		app.commands().add_async(command, p["title"].as_string_or(command), "",
			[this, plugin, command](const Json& args, CommandRegistry::Done done) { run_command(plugin, command, args, std::move(done)); });
		reply(true, Json(true));
	};
	h["commands.execute"] = [this](const std::string& plugin, const Json& p, Reply reply) {
		const std::string command = p["command"].as_string();
		if (const std::string why = command_error(plugin, command); !why.empty()) {
			add_log(plugin, "error", "commands.execute denied: " + why);
			reply(false, Json("permission denied: " + why));
			return;
		}
		app.commands().execute_async(command, p["args"].is_null() ? Json::object() : p["args"], [reply](Json value, std::string error) {
			if (error.empty()) reply(true, std::move(value));
			else reply(false, Json(error));
		});
	};

	h["log.write"] = [this](const std::string& plugin, const Json& p, Reply reply) { // a native program's (the host's: handle())
		add_log(plugin, p["level"].as_string_or("info"), p["message"].as_string());
		reply(true, Json(true));
	};

	h["workspace.folders"] = [workspace_roots](const std::string&, const Json&, Reply reply) {
		Json out = Json::array();
		const WorkspaceRoots roots = workspace_roots();
		for (const WorkspaceRoot& r : roots.list()) out.push(files::generic(r.path));
		reply(true, std::move(out));
	};
	h["workspace.read"] = [](const std::string&, const Json& p, Reply reply) {
		const fs::path path = u8path(p["path"].as_string());
		run_async([path, reply] {
			std::error_code ec;
			const auto size = fs::file_size(path, ec);
			if (ec) {
				reply(false, Json("cannot read " + files::generic(path) + ": " + ec.message()));
				return;
			}
			if (size > kMaxRead) {
				reply(false, Json("too big to read: " + files::generic(path)));
				return;
			}
			std::string text;
			if (!files::read(path, text)) reply(false, Json("cannot read " + files::generic(path)));
			else reply(true, Json(std::move(text)));
		});
	};
	h["workspace.write"] = [](const std::string&, const Json& p, Reply reply) {
		const fs::path path = u8path(p["path"].as_string());
		const std::string text = p["text"].as_string();
		run_async([path, text, reply] {
			std::error_code ec;
			if (path.has_parent_path()) fs::create_directories(path.parent_path(), ec);
			if (files::write(path, text)) reply(true, Json(true));
			else reply(false, Json("cannot write " + files::generic(path)));
		});
	};
	h["workspace.watch"] = [](const std::string&, const Json&, Reply reply) {
		reply(false, Json("workspace.watch is not available yet: use odin.events.on(\"file_saved\", ...)"));
	};
	h["workspace.find"] = [workspace_roots](const std::string&, const Json& p, Reply reply) {
		const WorkspaceRoots roots = workspace_roots();
		const std::string glob = p["glob"].as_string();
		const size_t limit = static_cast<size_t>(std::clamp(p["limit"].as_int(500), 1, 5000));
		run_async([roots, glob, limit, reply] {
			const GlobList globs(glob);
			Json out = Json::array();
			for (const WorkspaceRoot& r : roots.list()) {
				if (files::is_remote(r.path)) continue;
				std::error_code ec;
				fs::recursive_directory_iterator it(r.path, fs::directory_options::skip_permission_denied, ec), end;
				for (; !ec && it != end && out.size() < limit; it.increment(ec)) {
					const std::string name = it->path().filename().string();
					if (it->is_symlink(ec)) continue; // it may lead out of the workspace
					if (it->is_directory(ec)) {
						if (file_index::skipped_dir(name) || name == ".git") it.disable_recursion_pending();
						continue;
					}
					const std::string rel = files::relative_to(it->path(), r.path);
					if (!glob.empty() && !globs.matches(rel)) continue;
					out.push(roots.relative(it->path()));
				}
			}
			reply(true, std::move(out));
		});
	};
	h["workspace.search"] = [workspace_roots](const std::string&, const Json& p, Reply reply) {
		const WorkspaceRoots roots = workspace_roots();
		SearchOptions o;
		o.match_case = p["case"].as_bool();
		o.whole_word = p["word"].as_bool();
		o.regex = p["regex"].as_bool();
		const std::string query = p["query"].as_string();
		const std::string glob = p["glob"].as_string();
		const size_t limit = static_cast<size_t>(std::clamp(p["limit"].as_int(200), 1, 5000));
		if (query.empty()) {
			reply(false, Json("workspace.search: no query"));
			return;
		}
		run_async([roots, o, query, glob, limit, reply] {
			Json out = Json::array();
			const std::atomic<bool> cancelled{ false };
			for (const WorkspaceRoot& r : roots.list()) {
				if (files::is_remote(r.path) || out.size() >= limit) continue;
				text_search::TreeQuery q;
				q.root = r.path;
				q.matcher = Matcher(query, o);
				if (!q.matcher.valid()) {
					reply(false, Json("workspace.search: not a valid query"));
					return;
				}
				q.include = GlobList(glob);
				q.max_file_size = 8u << 20;
				q.no_links = true;
				q.max_hits = limit;
				q.skip_dir = [](std::string_view name) { return file_index::skipped_dir(name) || name == ".git"; };
				text_search::search_tree(q, cancelled, [&](std::vector<text_search::FileHits>&& batch) {
					for (const text_search::FileHits& f : batch)
						for (const text_search::Hit& hit : f.hits) {
							if (out.size() >= limit) return;
							out.push(Json::object({ { "path", roots.relative(r.path / u8path(f.path)) }, { "line", hit.line + 1 }, { "column", hit.column + 1 },
								{ "text", hit.preview } }));
						}
				});
			}
			reply(true, std::move(out));
		});
	};

	h["editor.active"] = [this](const std::string& plugin, const Json& p, Reply reply) {
		Document* doc = app.docs().current();
		if (!doc) {
			reply(true, Json());
			return;
		}
		const TextPos c = doc->cursor();
		Json out = Json::object({ { "path", doc->untitled() ? std::string() : plugin_path(files::generic(doc->path())) }, { "name", doc->name() },
			{ "language", doc->language() }, { "modified", doc->modified() }, { "untitled", doc->untitled() }, { "line", c.line + 1 },
			{ "column", c.column + 1 }, { "lines", doc->line_count() } });
		if (p["text"].as_bool()) {
			if (may_read(plugin, *doc)) out.set("text", std::string(doc->text())); // else no text: its fields are still useful
		}
		reply(true, std::move(out));
	};
	h["editor.selections"] = [this](const std::string& plugin, const Json&, Reply reply) {
		Document* doc = app.docs().current();
		if (!doc) {
			reply(true, Json::array());
			return;
		}
		TextRange r;
		if (!doc->selection(r)) r = TextRange{ doc->cursor(), doc->cursor() };
		Json selection = Json::object({ { "start", pos_json(r.from) }, { "end", pos_json(r.to) } });
		if (may_read(plugin, *doc)) selection.set("text", doc->selected_text());
		reply(true, Json::array({ std::move(selection) }));
	};
	h["editor.edit"] = [this](const std::string& plugin, const Json& p, Reply reply) {
		Document* doc = app.docs().current();
		if (!doc) {
			reply(false, Json("no document is open"));
			return;
		}
		if (!doc->untitled()) {
			const Grants g = grants_of(plugin);
			if (const std::string why = document_error(plugin, *doc, g.granted, true); !why.empty()) {
				reply(false, Json("permission denied: " + why));
				return;
			}
		}
		const std::string text = p["text"].as_string();
		TextRange r;
		if (p["range"].is_object()) doc->replace(TextRange{ pos_of(p["range"]["start"]), pos_of(p["range"]["end"]) }, text);
		else if (doc->selection(r)) doc->replace(r, text);
		else doc->insert(text);
		reply(true, Json(true));
	};
	for (const char* m : { "editor.decorate", "editor.diagnostics" })
		h[m] = [m](const std::string&, const Json&, Reply reply) { reply(false, Json(std::string(m) + " is not available yet")); };

	for (const auto place : { contrib::Place::Status, contrib::Place::Title, contrib::Place::Sidebar }) {
		const std::string ui_place = std::string("ui.") + contrib::place_key(place);
		h[ui_place + ".set"] = [this, place](const std::string& plugin, const Json& p, Reply reply) { contribute(plugin, place, p, reply); };
		h[ui_place + ".clear"] = [place](const std::string& plugin, const Json& p, Reply reply) {
			contrib::registry().remove(plugin, place, p["id"].as_string_or("main"));
			reply(true, Json(true));
		};
	}
	h["ui.quickpick"] = [this](const std::string& plugin, const Json& p, Reply reply) {
		if (!ui.quickpick(plugin, display_name(plugin), p, [reply](Json v) { reply(true, std::move(v)); })) reply(false, Json("another dialog is open"));
	};
	h["ui.input"] = [this](const std::string& plugin, const Json& p, Reply reply) {
		if (!ui.input(plugin, display_name(plugin), p, [reply](Json v) { reply(true, std::move(v)); })) reply(false, Json("another dialog is open"));
	};
	h["ui.modal.open"] = [this](const std::string& plugin, const Json& p, Reply reply) {
		if (!ui.modal(plugin, display_name(plugin), p, [reply](Json v) { reply(true, std::move(v)); })) reply(false, Json("another dialog is open"));
	};
	h["ui.modal.close"] = [this](const std::string& plugin, const Json&, Reply reply) {
		ui.close_modal(plugin);
		reply(true, Json(true));
	};
	h["ui.toast"] = [this](const std::string& plugin, const Json& p, Reply reply) {
		const bool error = p["kind"].as_string() == "error";
		app.toast().show(error ? Toast::Kind::Error : Toast::Kind::Info, display_name(plugin) + ": " + p["text"].as_string());
		reply(true, Json(true));
	};
	h["ui.inbox.add"] = [this](const std::string& plugin, const Json& p, Reply reply) {
		inbox::Item item;
		item.kind = "result";
		item.id = "plugin-" + plugin + "-" + p["id"].as_string_or(std::to_string(now_seconds()));
		item.title = p["title"].as_string_or(display_name(plugin));
		item.body = p["body"].as_string();
		item.who = display_name(plugin);
		item.emoji = "\xF0\x9F\xA7\xA9"; // 🧩
		item.time = now_seconds();
		app.inbox().add(std::move(item));
		reply(true, Json(true));
	};

	h["config.get"] = [this](const std::string& plugin, const Json& p, Reply reply) {
		const Json s = settings_of(plugin);
		const std::string key = p["key"].as_string();
		reply(true, key.empty() ? s : s[key]);
	};
	h["config.set"] = [this](const std::string& plugin, const Json& p, Reply reply) {
		std::string error; // written to editor.toml; config_changed on the bus tells the plugin
		if (app.config().set_plugin_setting(plugin, p["key"].as_string(), p["value"], &error)) reply(true, Json(true));
		else reply(false, Json("config.set: " + error));
	};

	auto secrets_store = [] {
		return account::make_secure_store(account::store_service("dev.odin.plugins"), files::config_dir() / "plugins" / "secrets.json");
	};
	h["secrets.get"] = [secrets_store](const std::string& plugin, const Json& p, Reply reply) {
		const std::string key = plugin + "/" + p["key"].as_string();
		run_async([secrets_store, key, reply] {
			std::string v;
			reply(true, secrets_store()->get(key, v) ? Json(v) : Json());
		});
	};
	h["secrets.set"] = [secrets_store](const std::string& plugin, const Json& p, Reply reply) {
		const std::string key = plugin + "/" + p["key"].as_string();
		const std::string value = p["value"].as_string();
		run_async([secrets_store, key, value, reply] { reply(secrets_store()->set(key, value), Json(true)); });
	};
	h["secrets.delete"] = [secrets_store](const std::string& plugin, const Json& p, Reply reply) {
		const std::string key = plugin + "/" + p["key"].as_string();
		run_async([secrets_store, key, reply] { reply(secrets_store()->erase(key), Json(true)); });
	};

	h["process.spawn"] = [this](const std::string&, const Json& p, Reply reply) {
		std::vector<std::string> argv;
		for (const Json& a : p["command"].items()) argv.push_back(a.is_string() ? a.as_string() : a.dump());
		if (argv.empty()) {
			reply(false, Json("process.spawn: command = { \"program\", \"arg\", ... } is needed"));
			return;
		}
		if (machine) { // where the workspace is
			const std::string there = p["cwd"].is_string() ? plugin_path(p["cwd"].as_string()) : remote::host_path(app.workspace().current_root());
			machine->exec(argv, there, {}, p["input"].as_string(), [reply, program = argv.front()](remote::Result<remote::ExecResult> r) {
				if (!r.ok()) return reply(false, Json("cannot start " + program + ": " + r.error->message));
				if (r.value.out.size() > kMaxOutput) r.value.out.resize(kMaxOutput);
				if (r.value.err.size() > kMaxOutput) r.value.err.resize(kMaxOutput);
				reply(true, Json::object({ { "code", r.value.code }, { "stdout", std::move(r.value.out) }, { "stderr", std::move(r.value.err) } }));
			});
			return;
		}
		fs::path cwd = p["cwd"].is_string() ? u8path(p["cwd"].as_string()) : app.workspace().current_root();
		if (cwd.empty() || is_remote_cwd(cwd)) cwd = files::home();
		const std::string input = p["input"].as_string();
		run_async_slow([argv, cwd, input, reply] { // a long program does not hold the workers the editor needs
			ProcessResult r = Process::run(argv, cwd, input);
			if (!r.started) {
				reply(false, Json("cannot start " + argv.front()));
				return;
			}
			if (r.out.size() > kMaxOutput) r.out.resize(kMaxOutput);
			if (r.err.size() > kMaxOutput) r.err.resize(kMaxOutput);
			reply(true, Json::object({ { "code", r.exit_code }, { "stdout", std::move(r.out) }, { "stderr", std::move(r.err) } }));
		});
	};
	h["process.kill"] = [](const std::string&, const Json&, Reply reply) {
		reply(false, Json("process.kill is not available yet: process.spawn runs a program to its end"));
	};
	h["http.request"] = [](const std::string&, const Json& p, Reply reply) {
		account::HttpRequest req;
		req.method = p["method"].as_string_or("GET");
		req.url = p["url"].as_string();
		req.body = p["body"].as_string();
		req.timeout_seconds = std::clamp(p["timeout"].as_int(30), 1, 300);
		req.max_bytes = 16LL << 20;
		for (const auto& [k, v] : p["headers"].members()) req.headers.emplace_back(k, v.as_string());
		run_async_slow([req, reply] {
			const account::HttpResponse r = account::curl_http(req);
			if (r.status == 0) reply(false, Json(r.error.empty() ? std::string("no answer") : r.error));
			else reply(true, Json::object({ { "status", r.status }, { "body", r.body } }));
		});
	};
}

void HostClient::init() {
	Impl& m = *impl_;
	m.install_handlers();
	m.ui.on_log_action = [&m](const std::string& action) {
		if (action == "reload") {
			if (!m.devs.empty()) m.reload_devs();
			else m.reload_all();
		} else if (action == "restart") {
			HostClient::of(m.app).restart_host();
		} else if (action == "clear") {
			m.log.lines.clear();
			m.ui.refresh_log();
		}
	};
	CommandRegistry& c = m.app.commands();
	c.add("plugins.log", "Plugins: Show Plugin Log", "", [&m] { m.ui.open_log(); });
	c.add("plugins.restart_host", "Plugins: Restart Plugin Host", "", [this] { restart_host(); });
	c.add("plugins.reload_dev", "Plugins: Reload Development Plugins", "", [&m] { m.reload_devs(); }, [&m] { return !m.devs.empty(); });
	m.signal_listener = signals::subscribe([&m](const signals::Signal& s) { m.on_signal(s); });
	// --plugin-dev <folder> (several: one per line)
	if (const char* dev = std::getenv("ODIN_PLUGIN_DEV"); dev && *dev) {
		std::string_view rest(dev);
		while (!rest.empty()) {
			const size_t nl = rest.find('\n');
			if (const std::string_view folder = rest.substr(0, nl); !folder.empty()) develop(u8path(folder));
			rest = nl == std::string_view::npos ? std::string_view() : rest.substr(nl + 1);
		}
	}
}

void HostClient::shutdown() {
	Impl& m = *impl_;
	m.dev_timer.cancel();
	m.restart_timer.cancel();
	if (m.signal_listener >= 0) signals::unsubscribe(m.signal_listener);
	m.signal_listener = -1;
	m.stop(false);
}

void HostClient::load(LoadSpec spec, std::function<void(bool ok, const std::string& error)> done) { impl_->load(std::move(spec), std::move(done)); }
void HostClient::unload(const std::string& id) { impl_->unload(id); }

bool HostClient::loaded(const std::string& id) const {
	const auto it = impl_->plugins.find(id);
	return it != impl_->plugins.end() && it->second.state == "loaded";
}

std::vector<std::string> HostClient::loaded_ids() const {
	std::vector<std::string> out;
	for (const auto& [id, p] : impl_->plugins)
		if (p.state == "loaded") out.push_back(id);
	return out;
}

void HostClient::invoke(const std::string& id, const std::string& command, Json args, std::function<void(bool ok, const Json& value)> done) {
	impl_->invoke(id, command, std::move(args), std::move(done));
}

void HostClient::send_event(const std::string& kind, Json data, const std::string& only) {
	impl_->deliver(kind, data, [&](const std::string& id) { return only.empty() || id == only; });
}

void HostClient::run(const std::string& id, const std::string& command, const Json& args, std::function<void(Json result, std::string error)> done) {
	impl_->run_command(id, command, args, std::move(done));
}

void HostClient::request(const std::string& method, Json params, std::function<void(bool ok, const Json& value)> done) {
	const std::string id = params["id"].as_string();
	impl_->ask(id, method, std::move(params), std::move(done));
}

std::vector<std::string> HostClient::granted(const std::string& id) const {
	Impl::Grants g = impl_->grants_of(id);
	return g.ok ? std::move(g.granted) : std::vector<std::string>{};
}

std::string HostClient::state(const std::string& id, std::string* why) const {
	const auto it = impl_->plugins.find(id);
	if (it == impl_->plugins.end()) return {};
	if (why && (it->second.state == "failed" || it->second.state == "stopped")) *why = it->second.detail;
	return it->second.state;
}

bool HostClient::run_on(std::shared_ptr<remote::Host> machine) {
	Impl& m = *impl_;
	if (m.machine == machine) return false;
	m.restart_timer.cancel();
	m.stop(false);
	m.machine = std::move(machine);
	m.disabled = false;
	m.crashes.reset();
	return true;
}

void HostClient::attach(LoadSpec spec, Program program) {
	Impl& m = *impl_;
	const std::string id = spec.id;
	m.forget_contributions(id);
	Impl::Plugin& p = m.plugins[id];
	const bool in_host = !p.program && p.state == "loaded";
	if (in_host && m.running()) m.request("plugin.unload", Json::object({ { "id", id } }), {});
	p.spec = std::move(spec);
	p.state = "loading";
	p.detail.clear();
	p.dir_there.clear();
	p.program = std::move(program);
	p.program_crashes = 0;
	m.sync_states();
}

void HostClient::program_state(const std::string& id, ProgramState state, const std::string& why) {
	Impl& m = *impl_;
	const auto it = m.plugins.find(id);
	if (it == m.plugins.end() || !it->second.program) return;
	Impl::Plugin& p = it->second;
	switch (state) {
	case ProgramState::Running:
		p.state = "loaded";
		p.detail.clear();
		m.add_log(id, "info", "its program is running");
		m.let_go(id, {});
		break;
	case ProgramState::Restarting:
		p.state = "loading";
		m.forget_contributions(id);
		m.add_log(id, "error", why);
		if (p.program_crashes++ == 0) // said once, not at every restart
			m.app.toast().show(Toast::Kind::Info, why, "Plugin Log", [&m] { m.ui.open_log(); });
		break;
	case ProgramState::GaveUp:
		p.state = "stopped";
		p.detail = why;
		m.forget_contributions(id);
		m.let_go(id, why);
		m.add_log(id, "error", why);
		m.app.toast().show(Toast::Kind::Error, why, "Plugin Log", [&m] { m.ui.open_log(); }, 10.0);
		for (auto& l : m.failed_listeners) l(id, why);
		break;
	case ProgramState::Failed: m.plugin_failed(id, why); return;
	}
	m.sync_states();
}

void HostClient::program_dir(const std::string& id, const std::string& dir) {
	if (const auto it = impl_->plugins.find(id); it != impl_->plugins.end()) it->second.dir_there = dir;
}

void HostClient::program_log(const std::string& id, const std::string& level, const std::string& text) { impl_->add_log(id, level, text); }

void HostClient::program_request(const std::string& id, const std::string& method, const Json& params, Reply reply, Reply denied) {
	Impl& m = *impl_;
	if (!reply)
		reply = [&m, id, method](bool ok, Json value) {
			if (ok) return;
			post_ui([&m, id, method, why = value.is_string() ? value.as_string() : value.dump()] { m.add_log(id, "error", method + ": " + why); });
		};
	if (!denied) denied = [](bool, Json) {}; // (the log has it)
	m.route(id, method, params, std::move(reply), denied);
}

Json HostClient::settings(const std::string& id) const { return impl_->settings_of(id); }

void HostClient::on_forget(std::function<void(const std::string& id)> listener) { impl_->forget_listeners.push_back(std::move(listener)); }
void HostClient::on_state(std::function<void()> listener) { impl_->state_listeners.push_back(std::move(listener)); }
void HostClient::on_develop(std::function<void(const Installed& plugin)> apply) { impl_->dev_apply = std::move(apply); }

void HostClient::on_failed(std::function<void(const std::string& id, const std::string& reason)> listener) {
	impl_->failed_listeners.push_back(std::move(listener));
}

void HostClient::set_handler(const std::string& method, Handler handler) { impl_->handlers[method] = std::move(handler); }

bool HostClient::running() const { return impl_->running(); }
bool HostClient::disabled() const { return impl_->disabled; }

void HostClient::restart_host() {
	Impl& m = *impl_;
	m.stop(true);
	m.disabled = false;
	m.crashes.reset();
	m.add_log("", "info", "restarting the plugin host");
	m.reload_all();
	m.sync_states();
}

void HostClient::open_log() { impl_->ui.open_log(); }
bool HostClient::dialog_open() const { return !impl_->ui.open_dialog().empty(); }

void HostClient::develop(const fs::path& folder) { impl_->develop(folder); }

void HostClient::test(const std::string& what) {
	Impl& m = *impl_;
	if (what.starts_with("dev:")) develop(u8path(what.substr(4)));
	else if (what == "log") m.ui.open_log();
	else if (what == "logclose") m.ui.close_log();
	else if (what == "killhost") {
		if (m.proc || m.link) {
			std::fprintf(stderr, "[plugins] killing the host (pid %lld)\n", m.pid);
			if (m.link) m.link->kill();
			else m.proc->kill();
		}
	} else if (what == "restart") restart_host();
	else if (what == "reload") m.reload_devs();
	else if (what.starts_with("invoke:")) {
		// invoke:<command>[:k=v;k=v]
		const std::string rest = what.substr(7);
		const size_t colon = rest.find(':');
		const std::string command = rest.substr(0, colon);
		const auto owner = m.command_owner.find(command);
		if (owner == m.command_owner.end()) {
			std::fprintf(stderr, "[plugins] invoke %s: no plugin has it\n", command.c_str());
			return;
		}
		invoke(owner->second, command, colon == std::string::npos ? Json::object() : kv_args(rest.substr(colon + 1)), [command](bool ok, const Json& v) {
			std::fprintf(stderr, "[plugins] invoke %s -> %s %s\n", command.c_str(), ok ? "ok" : "error", v.dump().c_str());
		});
	} else if (what.starts_with("event:")) {
		const std::string rest = what.substr(6);
		const size_t colon = rest.find(':');
		signals::Signal s; // on the bus, as the editor's own: who hears it is what is tested
		s.kind = rest.substr(0, colon);
		const Json vars = colon == std::string::npos ? Json::object() : kv_args(rest.substr(colon + 1));
		for (const auto& [k, v] : vars.members()) s.vars[k] = v.as_string();
		signals::emit(s);
	} else if (what == "dump") {
		std::fprintf(stderr, "[plugins] host %s%s, pid %lld, crashes %d\n", m.running() ? "running" : "stopped", m.disabled ? " (disabled)" : "", m.pid,
			m.crashes.recent());
		for (const auto& [id, p] : m.plugins)
			std::fprintf(stderr, "[plugins] plugin %s %s%s%s\n", id.c_str(), p.state.c_str(), p.detail.empty() ? "" : ": ", p.detail.c_str());
		for (const auto& [command, owner] : m.command_owner) {
			const Command* c = m.app.commands().find(command);
			std::fprintf(stderr, "[plugins] command %s \"%s\" of %s, in palette %d\n", command.c_str(), c ? c->title.c_str() : "?", owner.c_str(),
				c && (!c->available || c->available()) ? 1 : 0);
		}
		for (const contrib::Item* i : contrib::registry().items(contrib::Place::Status))
			std::fprintf(stderr, "[plugins] status %s/%s=%s%s\n", i->owner.c_str(), i->id.c_str(), i->text.c_str(), i->command.empty() ? "" : (" -> " + i->command).c_str());
		std::fprintf(stderr, "[plugins] dialog %s\n", m.ui.open_dialog().empty() ? "none" : m.ui.open_dialog().c_str());
	} else m.ui.test(what); // pick:<n>, filter:<t>, input:<text>, modal:<button>, cancel, dialog (the open one on stderr)
}

} // namespace ed::plugins
