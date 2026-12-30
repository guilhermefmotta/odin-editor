// The bots under each WORKSPACES row (docs/plans/multitasking.md B5, B2e). The sidebar's TEAM & BOTS
// section is gone: who works where is shown under the workspace it works in, for every workspace,
// read from the activity model (src/activity, no polling of its own):
//
//   ▾ ● Workspace 1           wsA · 2 sessions · needs you
//     [owl] Maestro            ◆ permission
//           Permission A2
//     [owl] Maestro            ● working 2m
//           long job A1
//        +2 idle
//
// The rows (workspace/workspace_bots_model): the bot's mascot (22 px, under the workspace's dot) and name, its
// state at the right, what it works on below. A click goes to it (its workspace, its tab, the card that waits: ActivityHub::act "open");
// hovering shows ✕ (stop). A workspace's bots are open by default when it is the one shown or one of
// them needs the user; ▾ / ▸ on its row folds them (kept per workspace: wslist::Entry::bots).
//
// Where TEAM & BOTS' other functions went: New Bot… in WORKSPACES' "+" menu (with New Workspace,
// New Session); Team… / New Bot… / Bots Board… in the title-bar Activity pill's right-click menu and the
// command palette; a bot's queue as "☰ n" on its row.
//
// B2e: a click on a workspace row that needs the user fronts the waiting session (not the last front
// tab); Mod+Alt+N ("Go to Next Needs You") cycles every waiting item across workspaces.
#pragma once

#include "activity/activity_model.hpp"
#include "core/raven.hpp"
#include "workspace/workspace_bots_model.hpp"
#include "workspace/workspace_list.hpp"

#include <Raven.h>

#include <deque>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace ed {

class EditorApp;
class WorkspacesPanel;

class WorkspaceBots {
public:
	WorkspaceBots(EditorApp& app, WorkspacesPanel& panel);
	~WorkspaceBots();
	void init();
	void shutdown();

	// ---- the rows (WorkspacesPanel::rebuild_rows) ----
	// the rows are about to be built again
	void begin();
	// the glyph before a workspace's dot: "▾" open, "▸" folded, "" no bots there
	std::string disclosure(const wslist::Entry& w, bool current) const;
	// after a workspace's row went into `list`: its ▾ bound, its bots' rows added below it
	void add(Rid list, Rid row, const wslist::Entry& w, bool current);

	// ---- B2e ----
	// a click on a workspace row: the session that waits for the user there is fronted (true); false:
	// nothing waits (the row switches as usual)
	bool front_waiting(const std::string& workspace);
	// Mod+Alt+N: the next item that needs the user, across workspaces
	void next_needs_you();

	// EDITOR_RUN "workspaces:bots:<what>": dump, fold:<n>, unfold:<n>, idle:<n> (its idle ones shown /
	// hidden), click:<n>:<row>, stop:<n>:<row>, row:<n> (a click on workspace row n: B2e), next, plus,
	// pill, hint (the one-time hint again)
	void test(const std::string& what);

private:
	struct RowUi {
		Rid row = R_INVALID_ID, title = R_INVALID_ID, status = R_INVALID_ID, kill = R_INVALID_ID, qbox = R_INVALID_ID, qlabel = R_INVALID_ID;
		std::string id;
	};
	struct WsUi {
		std::string signature; // open + the block's structure: a change rebuilds the rows
		std::vector<RowUi> rows;
	};
	struct Binding {
		WorkspaceBots* self = nullptr;
		std::string workspace, id;
		int what = 0; // 0 go to the row's item, 1 stop it, 2 fold / unfold, 3 idle shown / hidden
		Rid kill = R_INVALID_ID;
	};
	wsbots::Block block(const std::string& workspace) const;
	bool open(const wslist::Entry& w, bool current) const;
	std::string signature(const wslist::Entry& w, bool current) const;
	void model_changed();
	void update_texts(const std::string& workspace, const wsbots::Block& b);
	void toggle(const std::string& workspace);
	void act(const std::string& id, const std::string& action);
	void open_plus_menu();
	void open_pill_menu(float x, float y);
	Binding& bind(const std::string& workspace, const std::string& id, int what);
	static void on_clicked(Rid button, void* user_data);
	static int on_row_event(Rid row, const REvent* event, void* user_data);
	static int on_pill_event(Rid pill, const REvent* event, void* user_data);
	static int64_t now();

	EditorApp& app_;
	WorkspacesPanel& panel_;
	int listener_ = -1;
	std::map<std::string, WsUi> shown_; // per workspace id, as last built
	std::set<std::string> show_idle_;   // the workspaces whose idle sessions are listed
	std::deque<Binding> bindings_;
	std::string last_jump_;             // the item Mod+Alt+N went to last
	Timer tick_, change_timer_, fit_timer_;
	Rid menu_ = R_INVALID_ID;
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace ed
