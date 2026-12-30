// WORKSPACES, the sidebar section beside AI SESSIONS: this window's workspaces (workspace/
// workspace_list). A workspace is a set of folders with its own editor tabs and its own AI
// sessions; the window shows one at a time. A click on another row switches the window to it in
// place (Workspace::switch_to): its folders become the explorer's roots, its tabs come back, its
// AI session tabs show and AI SESSIONS lists its sessions. The panels stay as they are. The
// sessions of the other workspaces go on running in the background: their row shows how many
// are open and whether one works or needs the user; under it, the bots working there
// (workspace/workspace_bots: TEAM & BOTS' place now). A row that needs the user fronts what waits.
//
// Double-click / F2: rename in place; right click: Switch To, Rename…, Add Folder…, Remove
// Folder…, Close Workspace. "+": New Workspace…, New Session, New Bot…, Team….
//
// The list and the active workspace are kept in <config>/workspaces.json. Several Odin windows may
// run at once: each writes the file read again and merged under a short lock (workspaces.json.lock,
// core/file_lock), so a workspace made or changed in one is never lost by another's write
// (wslist::merge). A workspace opens in ONE window only: the window showing it (or running its
// sessions) holds an OS lock on <config>/workspaces/<id>.lock; another window asked to show it
// asks that one to come forward with it (the IPC "focus_workspace") and stays where it is. Its
// tabs file, change ledger and session tabs have a single writer so.
#pragma once

#include "app/module.hpp"
#include "core/raven.hpp"
#include "workspace/workspace_list.hpp"

#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace ed {

namespace session {
struct SessionRecord;
}
class WorkspaceRoots;
class FileLock;
class WorkspaceBots;
class ModalPanel;

namespace fs = std::filesystem;

class WorkspacesPanel : public Module {
public:
	explicit WorkspacesPanel(EditorApp& app);
	~WorkspacesPanel() override;
	void init() override;
	void shutdown() override;

	bool ready() const { return started_; }
	const wslist::List& list() const { return list_; }
	const std::string& active_id() const { return list_.active; }
	// the active workspace's name ("" none yet), and whether the user gave it
	std::string name() const;
	bool custom_name() const;

	// Workspace::set_roots, about to open other folders without being asked by WORKSPACES (Open
	// Folder, a recent, Back to Project, a remote folder): the workspace with these folders is
	// switched to, else the active one takes them when it has none, else a new one is made. True
	// when it took care of it (the roots changed through activate), false: go on as usual.
	bool route_open(const WorkspaceRoots& roots, const fs::path& file);
	// the window switches to that workspace: false when it is not there or the user cancelled
	// (unsaved work in the tabs being closed)
	bool activate(const std::string& id);
	// at start (no arguments): the last active workspace, its tabs and AI session tabs; false when
	// there is none to restore (the start screen shows)
	bool restore();

	// the workspace a session belongs to: the one its record names, else the one whose folders hold
	// it, else the active one (`by_active` then)
	std::string workspace_of(const session::SessionRecord& record, bool* by_active = nullptr) const;
	// how the active workspace lists it: its own, from its folder (pinned to no workspace), not at all
	wslist::Listing listing_of(const session::SessionRecord& record) const;
	// pinned to a workspace (that still exists)
	bool pinned(const session::SessionRecord& record) const;
	// the workspace a session in `folder` goes in: the one holding it; the active one when it has no
	// folder yet (it takes `folder`); else a new one with it when `create`, else the active one
	std::string workspace_for_folder(const fs::path& folder, bool create);
	// New Workspace: a workspace with `folder` (the active one takes it when it has none), switched
	// to, its first AI session started there (on `engine`, "" the default one) only when `with_session` (none by
	// default: an empty "New session" counted as one, docs/plans/multitasking.md M1)
	void new_workspace(const fs::path& folder, const std::string& engine, bool with_session = false);
	// the engine the shown workspace's new sessions start on ("" the default one), and its change
	std::string engine_here() const;
	void set_engine_here(const std::string& engine);
	// every bot at work in it stops: sessions, delegated bots, flows, what waits its turn (all resumable)
	void stop(const std::string& id);

	// Workspace::switch_to: the user did not cancel (no unsaved work kept the tabs) and the window is
	// about to show `id`: it becomes the active one only now (rows drawn while the unsaved-changes
	// question is up still show the one that was active)
	void switch_committed(const std::string& id);
	// Exit / the close button: the shown workspace's session tabs captured before the editor tabs
	// close (closing them can bring a session tab in front); `frozen` until the window goes (false:
	// the user cancelled the quit)
	void capture_for_quit(bool frozen);

	// another Odin window holds that workspace (it is open there)
	bool held_elsewhere(const std::string& id);
	// another window asked (IPC focus_workspace): this window shows that workspace and comes forward
	// (and that session of it in front, when `session` is given)
	bool focus_from_other_window(const std::string& id, const std::string& session = {});
	// the window holding `id` is asked to show it (and `session` in it); on a worker: an IPC call
	void ask_owner_to_focus(const std::string& id, const std::string& session = {});
	// workspaces.json read again: what another window made or changed comes in (nothing written);
	// a folder of the shown workspace that was missing and is back opens again
	void sync();
	// the shown workspace's folders that are missing on disk now (kept in it, shown "missing")
	std::vector<std::string> missing_roots() const;

	void rename(const std::string& id, const std::string& text);
	// the Workspace board's column override ("" automatic; `from` the derived column it had then) and
	// pin, saved with the list; false: no such workspace or nothing changed
	bool set_board_state(const std::string& id, const std::string& stage, const std::string& from, bool pinned);
	// its sessions stopped (asked first when some are open, unless `ask` is false: the caller asked),
	// its entry gone; the active one: the window switches to another first (none left: no folder)
	void close(const std::string& id, bool ask = true);
	void add_folder(const std::string& id);
	void remove_folder(const std::string& id, float x, float y);
	// a session opened, closed, or its state changed: the rows and the saved list follow
	void sessions_changed();
	void rebuild_rows();
	// its bots under its row folded (0), open (1), as by default (-1): kept in workspaces.json
	void set_bots_open(const std::string& id, int open);

	// EDITOR_RUN "workspaces:dump", "rename:<name>", "click:<n>", "menu:<n>", "new:<folder>",
	// "add:<folder>", "close:<n>", "rename-row:<n>"
	void test(const std::string& what);

private:
	void load();
	void save();
	// this window holds the workspace's lock (taken now when free); false: another window has it
	bool hold(const std::string& id);
	void let_go(const std::string& id);
	// a workspace closed: its files (tabs, change ledger and baselines, search scope) go
	void forget_files(const std::string& id);
	void save_soon();
	// a missing folder of the shown workspace is back: it opens again (true)
	bool reopen_missing();
	void workspace_changed(bool switched);
	// folders that left a workspace (the user removed them): their changes leave its ledger
	void roots_left(const std::string& id, const std::vector<std::string>& before, const std::vector<std::string>& after);
	// the active workspace's session tabs as they are now (before it is left / saved)
	void capture();
	void refresh_repos();
	void update_activity();
	void open_menu(size_t index, float x, float y);
	void rename_row(size_t index, bool inline_field);
	// a sheet of every AI session the workspace has had (open or not), newest first: a click opens it
	// in a tab (the workspace shown first). A workspace row's double-click, its menu's "All Sessions…"
	void show_all_sessions(size_t index);
	static void on_session_clicked(Rid button, void* user_data);
	static void on_row_clicked(Rid button, void* user_data);
	static int on_row_event(Rid row, const REvent* event, void* user_data);

	wslist::List list_;
	wslist::List base_;      // the list as this window last read / wrote workspaces.json (save merges)
	std::map<std::string, std::unique_ptr<FileLock>> held_; // the workspaces this window holds (open here)
	bool applied_ = false;   // the active workspace's folders are the window's (set by activate)
	bool owner_ = false;     // this window keeps workspaces.json (holds workspaces.lock; no other running window does)
	std::unique_ptr<FileLock> lock_;
	std::unique_ptr<WorkspaceBots> bots_; // the bots under each row (B5, B2e)
	bool started_ = false;
	bool testing_ = false; // EDITOR_RUN close: no dialog
	std::map<std::string, std::vector<std::string>> repos_; // a workspace's folders' repositories
	std::map<std::string, wslist::Activity> activity_;      // its open AI sessions, now
	Rid list_box_ = R_INVALID_ID;
	struct RowBinding {
		WorkspacesPanel* self;
		size_t index;
	};
	std::deque<RowBinding> bindings_;
	std::vector<Rid> rows_;
	Rid menu_ = R_INVALID_ID;
	size_t menu_index_ = 0;
	std::unique_ptr<ModalPanel> sessions_sheet_; // show_all_sessions
	Rid sessions_list_ = R_INVALID_ID;
	std::string sessions_ws_;                    // the workspace it lists
	std::deque<std::string> session_keys_;       // a row's session (its button's user data)
	Timer save_timer_, activity_timer_;
	bool capture_frozen_ = false; // capture_for_quit: the tabs as they were before close_all
	// whether each local folder of the workspaces is on disk, as a worker last found it (a slow
	// network mount never stalls the rows); a folder not checked yet reads as there
	std::map<std::string, bool> root_on_disk_;
	bool roots_checking_ = false, roots_again_ = false, rows_from_check_ = false;
	bool cached_exists(const std::string& root) const;
	void check_roots();
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace ed
