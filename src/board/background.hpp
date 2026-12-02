// "Background": what runs without being in front, always in sight. The status bar's "⚙ N running"
// (hidden when nothing runs) counts, across every session and workspace: Claude's background shells
// and subagents (run_in_background, task_started), the builds Claude runs, pipelines watched, Run
// targets, routine runs (in the editor or its background service) and sessions paused by a usage
// limit until they resume. A click opens a drawer grouped by session: each row its kind, name,
// teammate, elapsed time, last output line and state (running / waiting for permission / stalled /
// paused until HH:MM), with Log (the output below, followed live), Open (the session at that task),
// Stop (the existing stop paths; agents ask first) and copy id. A background task that ends while
// its session is not in front says so (a toast with the teammate's face; a desktop notification
// when the editor is not in front).
//
// Event-driven: the sessions' activity, CI's cards, Run's states and the routines' runs say when
// to look again (coalesced); the elapsed times and the followed output move once a second only
// while the drawer is open and something runs.
#pragma once

#include "app/module.hpp"
#include "board/background_model.hpp"
#include "core/raven.hpp"

#include <Raven.h>

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace ed {

class ModalPanel;
class RichList;

class Background : public Module {
public:
	explicit Background(EditorApp& app);
	~Background() override;
	void init() override;
	void shutdown() override;

	void open();
	bool is_open() const;
	const std::vector<board::BgItem>& items() const { return items_; }
	// tests / screenshots: "select:<n>", "dump", "action:<n>:<log|open|stop|copy>"
	void test(const std::string& what);

private:
	void schedule();
	void collect();
	void update_status();
	void fill();
	void show_output(bool force);
	void act(const std::string& id, const std::string& action);
	void tick();
	void query_service();
	bool build();
	const board::BgItem* item(const std::string& id) const;
	static void on_button(Rid button, void* user_data);

	std::vector<board::BgItem> items_;
	board::EndWatch ends_;
	std::vector<std::pair<std::string, std::string>> service_runs_; // the background service's running routines (name, key)
	bool asking_service_ = false;
	std::string selected_;
	std::string shown_out_; // the output last put in the viewer
	Timer timer_, tick_;
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);

	std::unique_ptr<ModalPanel> modal_;
	std::unique_ptr<RichList> list_;
	Rid root_ = R_INVALID_ID, out_ = R_INVALID_ID, follow_ = R_INVALID_ID, out_title_ = R_INVALID_ID, count_ = R_INVALID_ID;
	Rid board_button_ = R_INVALID_ID, full_button_ = R_INVALID_ID, status_ = R_INVALID_ID;
};

} // namespace ed
