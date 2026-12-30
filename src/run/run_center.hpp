// "Run…": run what the places hold (Docker Compose services, Go mains, Spring Boot with
// Maven / Gradle, [[run]] targets of editor.toml), follow their logs, jump from an error
// or a stack frame in a log to the file and line (a container's paths mapped back to the
// host through the compose volumes). run/run_model.hpp has the detection and the parsing.
//
// Programs started here run in a process tree of their own and stop with the editor.
// Compose services run detached (docker compose up -d): they keep running after the
// editor closes; their logs are followed with `docker compose logs -f`, their states read
// with `docker compose ps` after an action and on `docker compose events` (only while the
// modal shows or one of the project's services runs). Nothing runs per frame at rest.
//
// Claude reaches it through the MCP tools run_targets / run_logs / run_start / run_stop /
// run_restart (app/editor_bridge.cpp).
#pragma once

#include "app/module.hpp"
#include "core/json.hpp"
#include "core/raven.hpp"
#include "run/run_model.hpp"

#include <Raven.h>

#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace ed {

namespace fs = std::filesystem;

class ModalPanel;
class Process;

class RunCenter : public Module {
public:
	explicit RunCenter(EditorApp& app);
	~RunCenter() override;
	void init() override;
	void shutdown() override;

	// the modal ("" keeps the selection)
	void open(const std::string& target_id = {});

	// --- what Claude's tools use (UI thread) ---
	// every target with its state, ports, kind
	Json targets_json() const;
	// a target by id, name, service name or a unique part of its name; nullptr with `error`
	const run::Target* resolve(const std::string& query, std::string& error) const;
	// the last lines of its log (`tail` lines, the last `since_seconds`, lines holding `grep`);
	// a Compose service's from `docker compose logs` (its whole history), `done` on the UI thread
	void logs(const run::Target& target, int tail, int since_seconds, const std::string& grep,
		std::function<void(std::string text)> done);
	// start / stop / restart: what happens, in a sentence
	std::string start(const run::Target& target, bool rebuild = false);
	// programs / compose services running on a remote target (the Ports sheet scans while > 0)
	size_t remote_running() const;
	std::string stop(const run::Target& target);
	std::string restart(const run::Target& target, bool rebuild = false);
	std::string state_of(const run::Target& target) const;
	// what runs now, for the status bar's Background drawer (board/background): its last log line
	struct RunningInfo {
		std::string id, name, place, state, last_line;
		bool remote = false;
	};
	std::vector<RunningInfo> running_info() const;
	// told when a target's state changes (UI thread)
	void on_change(std::function<void()> fn) { change_listeners_.push_back(std::move(fn)); }
	// the targets found again (a plugin's added or taken out: src/plugins)
	void rescan() { detect(); }
	// the shown log's error `index` opened at its line (tests drive it)
	void open_error(size_t index) { open_location(index); }

private:
	struct Line {
		double time = 0.0;
		std::string text;
	};
	struct Log {
		std::deque<Line> lines;
		size_t bytes = 0;
		std::string partial;
		uint64_t revision = 0;
	};
	struct State {
		std::string state = "stopped"; // stopped, starting, running, healthy, unhealthy, exited, failed
		int exit_code = 0;
		std::vector<std::string> live_ports; // "8080->80"
		bool user_stopped = false;
		bool restart_after_exit = false;
		bool told = false; // a crash toast shown
	};
	static constexpr size_t kMaxLogBytes = 5u << 20;

	void detect();
	bool build_modal();
	void refresh_list();
	void show_selected(bool force);
	void schedule_view();
	void update_status();
	const run::Target* selected() const;
	const run::Target* find(const std::string& id) const;
	void append(const std::string& id, std::string_view chunk);
	void note(const std::string& id, const std::string& line);
	void exited(const std::string& id, int code);
	// Compose
	std::vector<std::string> compose_argv(const run::Target& t, std::initializer_list<std::string> verbs) const;
	void compose_action(const run::Target& t, std::vector<std::string> verbs, const std::string& what);
	void refresh_ps(const fs::path& compose_file);
	void schedule_ps(const fs::path& compose_file);
	void follow(const run::Target& t);
	void watch_events();
	void open_location(size_t index);
	static void on_target_selected(Rid list, int index, void* user_data);
	static void on_error_activated(Rid list, int index, void* user_data);
	static void on_button(Rid button, void* user_data);
	static void on_filter(Rid input, const char* text, void* user_data);

	std::vector<run::Target> targets_;
	std::map<std::string, State> states_;
	std::map<std::string, Log> logs_;
	std::map<std::string, std::unique_ptr<Process>> processes_; // a program target's, by id
	std::map<std::string, std::unique_ptr<Process>> followers_; // `docker compose logs -f`, by target id
	std::map<std::string, std::unique_ptr<Process>> events_;    // `docker compose events`, by compose file
	std::map<std::string, std::unique_ptr<Timer>> ps_timers_;   // by compose file
	std::set<std::string> ps_running_;
	bool docker_ = false; // on this computer
	// docker on a remote target (docs/remote.md, phase 3): its login shell has it, by target key
	std::map<std::string, bool> docker_remote_;
	// docker where `path` (a target's cwd / compose file) is: this computer's or its remote's
	bool docker_on(const fs::path& path) const;
	int detect_generation_ = 0;
	bool detecting_ = false, detect_again_ = false;
	std::string last_id_; // the last target run / selected
	std::vector<std::function<void()>> change_listeners_;

	// the modal
	std::unique_ptr<ModalPanel> modal_;
	Rid root_ = R_INVALID_ID, list_ = R_INVALID_ID, log_ = R_INVALID_ID, errors_ = R_INVALID_ID, title_ = R_INVALID_ID;
	Rid start_ = R_INVALID_ID, stop_ = R_INVALID_ID, restart_ = R_INVALID_ID, rebuild_ = R_INVALID_ID, follow_ = R_INVALID_ID;
	Rid clear_ = R_INVALID_ID, filter_input_ = R_INVALID_ID, hint_ = R_INVALID_ID, count_ = R_INVALID_ID, status_ = R_INVALID_ID;
	std::vector<std::string> rows_; // target ids, in list order
	std::string shown_id_;
	uint64_t shown_revision_ = 0;
	std::string filter_;
	bool follow_tail_ = true;
	struct Shown {
		run::LogLocation location;
		std::string line;
	};
	std::vector<Shown> errors_shown_;
	Timer view_timer_;
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace ed
