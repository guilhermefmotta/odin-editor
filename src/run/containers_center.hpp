// "Containers…": every Docker container of the machine (docker ps -a), grouped by compose
// project, problems first; the selected one's log (docker logs -f), its stack frames opened
// at the host's file through its mounts; stop / start / restart / remove / a shell / inspect.
// run/docker_model.hpp has the parsing.
//
// Built for many containers (80 and more): one `docker events` stream for all of them (only
// while docker answers), bursts of events coalesced into one `docker ps` every 300 ms, run off
// the UI thread and applied as a diff (a virtual list: rows drawn on demand, the selection and
// scroll kept); `docker stats` once for all every 5 s, only while the modal shows; a log
// followed only for the selected container. Nothing runs per frame.
//
// What a session's Bash starts (docker compose up, docker run, docker start) is surfaced:
// its containers show "by <teammate>", one toast per launch once they settle ("shop: 23 up ·
// 1 unhealthy (api)"), one when they exit with an error.
//
// Claude reaches it through the MCP tool docker_containers and run_logs "container:<name>"
// (app/editor_bridge.cpp).
#pragma once

#include "app/module.hpp"
#include "core/json.hpp"
#include "core/raven.hpp"
#include "core/rich_list.hpp"
#include "run/docker_model.hpp"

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

class ContainersCenter : public Module {
public:
	explicit ContainersCenter(EditorApp& app);
	~ContainersCenter() override;
	void init() override;
	void shutdown() override;

	// the modal, a container (or a compose project's group) selected ("" keeps the selection)
	void open(const std::string& name_or_project = {});

	// a session's Bash command started containers: shown as started by `who`, a toast when they settle
	void surface(const std::string& command, const std::string& cwd, const std::string& who, const std::string& emoji, Rid avatar);

	// --- what Claude's tools use (UI thread; `done` on the UI thread) ---
	// every container (docker ps -a, read again), `all` false: the running ones only
	void containers_json(bool all, const std::string& project, std::function<void(Json result)> done);
	// a container's log: its last `tail` lines, the last `since_seconds`, lines holding `grep`
	void logs(const std::string& name, int tail, int since_seconds, const std::string& grep, std::function<void(std::string text)> done);
	// the shown log's frame `index` opened (tests drive it)
	void open_error(size_t index) { open_location(index); }

	enum class Docker { Unknown, Missing, Down, Up };
	Docker docker() const { return docker_; }

private:
	struct Row {
		enum class Kind : uint8_t { Group, Container } kind = Kind::Container;
		std::string key; // the group's key, or the container's id
	};
	struct Group {
		std::string key;   // the compose project, "" standalone, "\x01stopped" the stopped ones
		std::string title; // "shop"
		std::string dir;   // its working dir
		bool ours = false; // one of the session's places / worktrees
		std::vector<const run::Container*> containers;
	};
	struct Line {
		double time = 0.0;
		std::string text;
	};
	struct Surface {
		run::DockerLaunch launch;
		std::string who, emoji;
		Rid avatar = R_INVALID_ID;
		double started = 0.0;
		std::set<std::string> seen; // container ids matched so far
	};
	static constexpr size_t kMaxLogBytes = 4u << 20;
	static constexpr size_t kMaxLogLines = 20000;

	bool build_modal();
	void check_docker();
	void schedule_ps(double seconds = 0.3);
	void refresh_ps();
	void applied(std::vector<run::Container> list, bool ok, const std::string& error);
	void watch_events();
	void schedule_stats();
	void refresh_stats();
	void refresh_list();
	void show_selected(bool force);
	void schedule_view();
	void update_status();
	void follow(const run::Container& c);
	void stop_following();
	void append(std::string_view chunk);
	void action(const std::string& verb);
	void open_location(size_t index);
	void inspect_mounts(const std::string& id);
	void check_surfaces(bool timeout);
	bool matches(const Surface& s, const run::Container& c) const;
	bool ours(const std::string& dir) const;
	bool user_stopped(const std::string& id) const;
	const run::Container* container(const std::string& id) const;
	const run::Container* selected() const;
	const Row* selected_row() const;
	RichList::Row rich_row(const Row& row) const;
	void on_selected();
	void on_activated(int index);
	static void on_error_activated(Rid list, int index, void* user_data);
	static void on_button(Rid button, void* user_data);
	static void on_filter(Rid input, const char* text, void* user_data);
	static void on_log_filter(Rid input, const char* text, void* user_data);

	// docker of the remote workspace's host (docs/remote.md, phase 3) or this computer's ("")
	fs::path docker_cwd() const;
	void follow_target();
	std::string target_key_;
	Docker docker_ = Docker::Unknown;
	std::string docker_error_;
	std::vector<run::Container> containers_;
	std::map<std::string, run::ContainerStats> stats_; // by short id
	std::map<std::string, std::string> started_by_;    // container id -> "🦊 Fixo"
	std::set<std::string> crashed_;                    // died with an error while the editor watched
	std::set<std::string> user_stopped_;               // stopped / removed from here (no crash toast)
	std::map<std::string, std::vector<run::Volume>> mounts_; // container id -> its bind mounts
	std::vector<Surface> surfaces_;
	bool ps_running_ = false, ps_again_ = false;
	bool stats_running_ = false, stats_slow_ = false;
	bool loaded_ = false;
	std::unique_ptr<Process> events_;
	Timer ps_timer_, stats_timer_, surface_timer_, view_timer_;
	std::vector<std::function<void()>> after_ps_; // waiting for the next docker ps

	// the log of the selected container
	std::unique_ptr<Process> follower_;
	std::string follow_id_;
	std::deque<Line> lines_;
	size_t log_bytes_ = 0;
	std::string partial_;
	uint64_t revision_ = 0, shown_revision_ = 0;

	// the modal
	std::unique_ptr<ModalPanel> modal_;
	Rid root_ = R_INVALID_ID, list_ = R_INVALID_ID, log_ = R_INVALID_ID, errors_ = R_INVALID_ID, title_ = R_INVALID_ID;
	Rid stop_ = R_INVALID_ID, start_ = R_INVALID_ID, restart_ = R_INVALID_ID, remove_ = R_INVALID_ID, shell_ = R_INVALID_ID;
	Rid inspect_ = R_INVALID_ID, copy_ = R_INVALID_ID, follow_ = R_INVALID_ID, problems_ = R_INVALID_ID, hint_ = R_INVALID_ID;
	Rid filter_input_ = R_INVALID_ID, log_filter_input_ = R_INVALID_ID, count_ = R_INVALID_ID, status_ = R_INVALID_ID;
	Rid empty_ = R_INVALID_ID, empty_title_ = R_INVALID_ID, empty_text_ = R_INVALID_ID, retry_ = R_INVALID_ID, get_ = R_INVALID_ID;
	Rid ports_[4] = { R_INVALID_ID, R_INVALID_ID, R_INVALID_ID, R_INVALID_ID };
	std::vector<int> port_numbers_;
	std::vector<Group> groups_;
	std::vector<Row> rows_;
	std::vector<RichList::Row> shown_rows_; // what the list paints (set again only when it changed)
	std::unique_ptr<RichList> list_view_;
	std::set<std::string> folded_;   // group keys
	std::string selected_key_;       // the selected row's key (kept across refreshes)
	std::string shown_id_;
	std::string filter_, log_filter_;
	bool only_problems_ = false;
	bool follow_tail_ = true;
	struct Shown {
		run::LogLocation location;
		std::string line;
	};
	std::vector<Shown> errors_shown_;
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace ed
