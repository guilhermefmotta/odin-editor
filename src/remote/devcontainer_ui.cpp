#include "remote/devcontainer_ui.hpp"

#include "app/editor_app.hpp"
#include "core/crash.hpp"
#include "core/files.hpp"
#include "core/process.hpp"
#include "core/raven.hpp"
#include "core/toast.hpp"
#include "remote/ports_ui.hpp"
#include "remote/remote_ui.hpp"
#include "workspace/workspace.hpp"

#include <cstdlib>
#include <format>

#ifndef _WIN32
extern char** environ;
#endif

namespace ed {

namespace dc = remote::devcontainer;
namespace fs = std::filesystem;

namespace {

std::string joined(const std::vector<std::string>& argv) { return dc::shell_join(argv); }

// this computer's environment (${localEnv:NAME})
std::map<std::string, std::string> local_env() {
	std::map<std::string, std::string> out;
#ifdef _WIN32
	for (const char* name : { "HOME", "USERPROFILE", "USERNAME", "PATH" })
		if (const char* v = std::getenv(name)) out[name] = v;
#else
	for (char** e = environ; e && *e; ++e) {
		const std::string entry(*e);
		const size_t eq = entry.find('=');
		if (eq != std::string::npos) out[entry.substr(0, eq)] = entry.substr(eq + 1);
	}
#endif
	return out;
}

} // namespace

// what a reopen does, worked out on a worker
struct DevContainers::Plan {
	fs::path folder;          // the editor's path of the folder (local, or ssh://host/path)
	remote::Target docker;    // where docker runs: Local or the SSH host
	std::string host_folder;  // the folder as that host sees it
	bool rebuild = false;
	bool use_cli = true;
};

DevContainers::DevContainers(EditorApp& app, RemoteUi& ui) : app_(app), ui_(ui) {}
DevContainers::~DevContainers() { *alive_ = false; }

void DevContainers::init() {
	auto& c = app_.commands();
	auto folder_here = [this] {
		const fs::path f = app_.workspace().folder();
		return !f.empty() && !busy_;
	};
	c.add("remote.container.reopen", "Dev Containers: Reopen in Container (the folder's .devcontainer/devcontainer.json)", "", [this] { reopen(false); },
		folder_here);
	c.add("remote.container.open", "Dev Containers: Open Folder in Container...", "", [this] { open_folder(); }, [this] { return !busy_; });
	c.add("remote.container.rebuild", "Dev Containers: Rebuild Container (created again, its image built again)", "", [this] { reopen(true); },
		folder_here);
	c.add("remote.container.local", "Dev Containers: Reopen Folder Locally (on its host)", "", [this] { reopen_locally(); },
		[this] { return ui_.target().kind == remote::Target::Kind::Container; });
	c.add("remote.container.close", "Dev Containers: Close Container (back to the folder, the container stopped)", "", [this] { close(); },
		[this] { return ui_.target().kind == remote::Target::Kind::Container; });
}

fs::path DevContainers::record_file(const std::string& container) {
	std::string name = container;
	for (char& ch : name)
		if (!std::isalnum(static_cast<unsigned char>(ch)) && ch != '-' && ch != '_' && ch != '.') ch = '-';
	return files::config_dir() / "remote" / "containers" / (name + ".json");
}

std::optional<dc::Record> DevContainers::record(const remote::Target& target) {
	if (target.kind != remote::Target::Kind::Container) return std::nullopt;
	std::string text;
	if (!files::read(record_file(target.container), text)) return std::nullopt;
	const auto j = Json::parse(text);
	if (!j) return std::nullopt;
	return dc::Record::from_json(*j);
}

void DevContainers::reopen(bool rebuild) {
	// in a container already: its folder on its host is the one reopened
	if (ui_.target().kind == remote::Target::Kind::Container) {
		const auto r = record(ui_.target());
		if (!r) {
			app_.toast().show(Toast::Kind::Error, "This container was not opened by the editor: reopen its folder locally first.");
			return;
		}
		const remote::Target host = ui_.target().docker_host();
		open_folder_at(host.local() ? fs::path(r->folder) : fs::path(remote::join(host, r->folder)), rebuild);
		return;
	}
	const fs::path folder = app_.workspace().folder();
	if (folder.empty()) {
		open_folder();
		return;
	}
	open_folder_at(folder, rebuild);
}

void DevContainers::open_folder() {
	if (ui_.target().kind == remote::Target::Kind::Ssh) {
		// a folder of that host: its picker, which reopens the chosen folder in its container
		ui_.show_folder_picker({}, [this](const fs::path& uri) { open_folder_at(uri); });
		return;
	}
	app_.workspace().choose_folder_then([this](const fs::path& folder) { open_folder_at(folder); });
}

void DevContainers::open_folder_at(const fs::path& folder, bool rebuild) {
	if (busy_) {
		app_.status("Dev Containers: busy with the last one");
		return;
	}
	auto plan = std::make_shared<Plan>();
	plan->folder = folder;
	plan->rebuild = rebuild;
	plan->use_cli = app_.config().remote_devcontainer_cli;
	if (const auto split = remote::split_path(folder)) {
		if (split->target.kind != remote::Target::Kind::Ssh) {
			app_.toast().show(Toast::Kind::Error, "Dev Containers run on this computer's docker or an SSH host's (not " + split->target.label() + ").");
			return;
		}
		plan->docker = split->target;
		plan->host_folder = split->path;
	} else {
		plan->host_folder = files::generic(folder);
	}
	busy_ = true;
	app_.status("Dev Containers: reading {}…", plan->host_folder + "/.devcontainer");
	run(plan);
}

void DevContainers::run(std::shared_ptr<Plan> plan) {
	std::weak_ptr<bool> alive = alive_;
	auto say = [this, alive](std::string text) {
		post_ui([this, alive, text] {
			if (const auto a = alive.lock(); a && *a) app_.status("{}", text);
		});
	};
	run_async_slow([this, alive, plan, say] {
		// what went wrong, with the command and its output, for the Details of the toast
		std::string failure, details;
		dc::Record rec;
		std::string workspace;
		const std::string base = files::generic(plan->folder);
		auto editor_path = [&](const std::string& host_path) {
			return plan->docker.local() ? fs::path(host_path) : fs::path(remote::join(plan->docker, host_path));
		};
		auto exec = [&](const std::vector<std::string>& argv, ProcessResult& r) {
			r = Process::run(argv, plan->folder);
			if (r.started && r.exit_code == 0) return true;
			failure = std::format("{} failed{}", argv.size() > 1 ? argv[0] + " " + argv[1] : argv[0],
				!r.started ? std::string(": is docker installed (and on PATH) there?") : std::format(" (exit {})", r.exit_code));
			details = "$ " + joined(argv) + "\n" + r.out + r.err;
			return false;
		};
		do {
			// the configuration
			std::string text, config_file;
			for (const std::string& cand : dc::config_candidates()) {
				if (files::read(editor_path(plan->host_folder + "/" + cand), text)) {
					config_file = plan->host_folder + "/" + cand;
					break;
				}
			}
			if (config_file.empty()) {
				// .devcontainer/<name>/devcontainer.json: the first one
				for (const std::string& n : files::names(editor_path(plan->host_folder + "/.devcontainer"))) {
					if (n.empty() || n.back() != '/') continue;
					const std::string cand = dc::subfolder_config(n.substr(0, n.size() - 1));
					if (files::read(editor_path(plan->host_folder + "/" + cand), text)) {
						config_file = plan->host_folder + "/" + cand;
						break;
					}
				}
			}
			if (config_file.empty()) {
				failure = "No .devcontainer/devcontainer.json (or .devcontainer.json) in " + base;
				break;
			}
			std::string error;
			auto config = dc::parse(text, error);
			if (!config) {
				failure = error;
				details = config_file;
				break;
			}
			dc::Vars vars;
			vars.local_folder = plan->host_folder;
			vars.local_env = local_env();
			vars.devcontainer_id = dc::id_for(plan->host_folder, config_file);
			dc::substitute_all(*config, vars);
			dc::Commands k;
			k.folder = plan->host_folder;
			k.config_file = config_file;
			k.config_dir = remote::parent_posix(config_file);
			if (plan->docker.local()) {
				// a Windows / local path: the folder of the file as written
				const size_t cut = config_file.find_last_of("/\\");
				k.config_dir = cut == std::string::npos ? plan->host_folder : config_file.substr(0, cut);
			}
			ProcessResult r;
			std::string container;
			bool created = false;
			// the devcontainer CLI when it is there (it knows features): `devcontainer up`
			const bool cli = plan->use_cli && (plan->docker.local() ? !Process::which("devcontainer").empty()
																	: Process::run({ "sh", "-c", "command -v devcontainer" }, plan->folder).exit_code == 0);
			if (cli) {
				say(std::format("Dev Containers: devcontainer up ({})…", base));
				if (!exec(k.cli_up(plan->rebuild), r)) break;
				const auto up = dc::parse_cli_up(r.out, error);
				if (!up) {
					failure = error;
					details = r.out + r.err;
					break;
				}
				// its id: the name (the target's key) asked of docker
				ProcessResult n;
				if (!exec({ k.docker, "inspect", "--format", "{{.Name}}", up->container_id }, n)) break;
				container = std::string(n.out.substr(n.out.rfind('/', 0) == 0 ? 1 : 0));
				while (!container.empty() && (container.back() == '\n' || container.back() == '\r')) container.pop_back();
				if (container.empty()) container = up->container_id.substr(0, 12);
				workspace = up->remote_workspace_folder.empty() ? config->workspace_folder : up->remote_workspace_folder;
				if (!up->remote_user.empty()) config->remote_user = up->remote_user;
			} else {
				auto find = [&]() -> std::optional<dc::Existing> {
					ProcessResult f;
					if (!exec(config->compose() ? k.compose_find(*config) : k.find_existing(), f)) return std::nullopt;
					return dc::parse_existing(f.out);
				};
				std::optional<dc::Existing> existing = find();
				if (!failure.empty()) break;
				if (existing && plan->rebuild) {
					say("Dev Containers: removing " + existing->name + "…");
					if (!exec(config->compose() ? k.compose_down(*config) : k.remove(existing->name), r)) break;
					existing.reset();
				}
				if (!existing) {
					if (config->compose()) {
						say("Dev Containers: docker compose up…");
						if (!exec(k.compose_up(*config, plan->rebuild), r)) break;
					} else {
						if (!config->dockerfile.empty()) {
							say("Dev Containers: building the image (this can take a while)…");
							if (!exec(k.build(*config, plan->rebuild), r)) break;
						}
						say("Dev Containers: creating the container…");
						if (!exec(k.run(*config), r)) break;
					}
					existing = find();
					if (!existing) {
						if (failure.empty()) failure = "The container was created but docker does not list it";
						break;
					}
					created = true;
				} else if (!existing->running()) {
					say("Dev Containers: starting " + existing->name + "…");
					if (!exec(config->compose() ? k.compose_up(*config, false) : k.start(existing->name), r)) break;
				}
				container = existing->name;
				workspace = config->workspace_folder;
				// the lifecycle: postCreateCommand once, postStartCommand every start
				const std::vector<std::vector<std::string>>* lists[] = { created ? &config->post_create.argvs : nullptr, &config->post_start.argvs };
				for (const auto* list : lists) {
					if (!list) continue;
					for (const auto& argv : *list) {
						say("Dev Containers: " + joined(argv));
						if (!exec(k.exec(*config, container, argv), r)) break;
					}
					if (!failure.empty()) break;
				}
				if (!failure.empty()) break;
			}
			rec.container = container;
			rec.host = plan->docker.key().empty() ? std::string() : plan->docker.key();
			rec.folder = plan->host_folder;
			rec.config_file = config_file;
			rec.workspace = workspace.empty() ? "/" : workspace;
			rec.user = config->user();
			for (const auto& [name, value] : config->remote_env) rec.env.push_back(name + "=" + value);
			rec.forward_ports = config->forward_ports;
			rec.compose = config->compose();
			rec.shutdown_action = config->shutdown_action;
			std::error_code ec;
			fs::create_directories(record_file(container).parent_path(), ec);
			files::write(record_file(container), rec.to_json().dump());
		} while (false);
		post_ui([this, alive, plan, failure, details, rec] {
			const auto a = alive.lock();
			if (!a || !*a) return;
			busy_ = false;
			if (!failure.empty()) {
				app_.status("Dev Containers: {}", failure.substr(0, failure.find('\n')));
				app_.toast().show(Toast::Kind::Error, "Dev Containers: " + failure, details.empty() ? std::string() : "Details", [this, details] {
					const crash::UiWait ui_wait; // a native modal: no hang report while it is open
					Rmessage_box(app_.window(), "Dev Containers", details.substr(0, 6000).c_str(), R_MESSAGE_OK);
				}, 15.0);
				return;
			}
			remote::Target t;
			t.kind = remote::Target::Kind::Container;
			t.container = rec.container;
			t.host = plan->docker.host;
			t.user = plan->docker.user;
			t.port = plan->docker.port;
			app_.status("Dev Containers: opening {} in {}", rec.workspace, t.label());
			ui_.open_folder(fs::path(remote::join(t, rec.workspace)));
		});
	});
}

void DevContainers::connected(const remote::Target& target) {
	const auto r = record(target);
	if (!r) return;
	for (int port : r->forward_ports) {
		std::string error;
		ui_.ports().forward(port, 0, error, true);
	}
}

void DevContainers::reopen_locally() {
	const auto r = record(ui_.target());
	if (!r) {
		app_.toast().show(Toast::Kind::Error, "Which folder this container was opened from is not known.");
		return;
	}
	const remote::Target host = ui_.target().docker_host();
	const fs::path folder = host.local() ? fs::path(r->folder) : fs::path(remote::join(host, r->folder));
	if (host.local()) {
		ui_.disconnect();
		app_.workspace().open_folder(folder);
	} else {
		ui_.open_folder(folder);
	}
}

void DevContainers::close() {
	const auto r = record(ui_.target());
	const remote::Target host = ui_.target().docker_host();
	if (!r) return reopen_locally();
	reopen_locally();
	if (r->shutdown_action == "none") return;
	// stopped on its host (a host's: once the window is connected there again)
	auto on_host = [host](const std::string& path) { return host.local() ? fs::path(path) : fs::path(remote::join(host, path)); };
	const fs::path folder = on_host(r->folder), config = on_host(r->config_file);
	const dc::Record rec = *r;
	auto stop = [folder, config, rec] {
		run_async_slow([folder, config, rec] {
			dc::Commands k;
			k.folder = rec.folder;
			k.config_file = rec.config_file;
			k.config_dir = remote::parent_posix(rec.config_file);
			std::vector<std::string> argv = k.stop(rec.container);
			if (rec.compose) { // the compose files are the configuration's: read again
				std::string text, error;
				if (!files::read(config, text)) return;
				auto c = dc::parse(text, error);
				if (!c) return;
				argv = k.compose_stop(*c);
			}
			Process::run(argv, folder);
		});
	};
	if (host.local()) stop();
	else ui_.connect(host, stop);
	app_.status("Dev Containers: stopping {}", rec.container);
}

void DevContainers::workspace_changed() {
	const fs::path folder = app_.workspace().folder();
	if (folder.empty() || ui_.target().kind == remote::Target::Kind::Container) return;
	const std::string key = files::generic(folder);
	if (key == offered_) return;
	offered_ = key;
	std::weak_ptr<bool> alive = alive_;
	run_async_slow([this, alive, folder, key] {
		bool found = false;
		std::string text;
		for (const std::string& cand : dc::config_candidates()) found = found || files::read(folder / cand, text);
		if (!found) return;
		post_ui([this, alive, key] {
			const auto a = alive.lock();
			if (!a || !*a || files::generic(app_.workspace().folder()) != key) return;
			app_.toast().show(Toast::Kind::Info, "This folder has a Dev Container configuration.", "Reopen in Container", [this] { reopen(false); }, 10.0);
		});
	});
}

} // namespace ed
