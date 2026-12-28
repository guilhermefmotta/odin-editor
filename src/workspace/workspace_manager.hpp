// The Workspaces table ("Workspace: Manage Workspaces…", the Workspaces sheet's "Manage…"): every
// workspace of WORKSPACES as a row (its name and branch, repository, last active, AI sessions,
// unreviewed changes, what it takes on disk, its state), what they take altogether (the folders
// scanned, their linked worktrees, the session history), a treemap of the sizes (a click on a
// workspace zooms into it: its folders' top-level items, its worktrees and its history, sized
// beside it), a filter, an order, and the selected rows' actions: Open, Reveal, Close.
//
// The sizes are walked on a worker thread of their own (never the UI thread; a big tree like ~/dev
// with many services takes a while) and kept in <config>/workspace-sizes.json (workspace/
// workspace_sizes): the table shows the kept ones at once, the ones older than a while are walked
// again in the background, Refresh walks them all. Closing the table or Refresh cancels a walk.
// The facts (branch, sessions, ledger, worktrees, missing folders) are read on the worker too.
#pragma once

#include "app/module.hpp"
#include "core/raven.hpp"
#include "workspace/workspace_manager_model.hpp"
#include "workspace/workspace_sizes.hpp"

#include <Raven.h>

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace ed {

class ModalPanel;
class RichList;
class SizeTreemap;

class WorkspaceManager : public Module {
public:
	explicit WorkspaceManager(EditorApp& app);
	~WorkspaceManager() override;
	void init() override;
	void shutdown() override;

	void show();

	// EDITOR_RUN "wsmanage:open" (the table shown), "dump", "select:<n>", "sort:<key>" (active, size, name,
	// sessions, changes, repo, state), "filter:<text>", "check:<n>" (Space on row n), "zoom:<n>" / "zoom:out",
	// "more", "refresh", "enter" (opens the selected), "reveal" (prints only), "close-selected" (no question)
	void test(const std::string& what);

	// what the worker reads besides the sizes (per workspace)
	struct Facts {
		std::string branch;
		int sessions = 0, changes = 0, unreviewed = 0;
		uint64_t transcripts = 0, history = 0, ledger = 0;
		std::vector<std::string> worktrees;
		bool missing = false;
		// its folders as the file system has them (symlinks resolved: /tmp is /private/tmp on macOS), as
		// git names the worktrees
		std::vector<std::string> canonical;
	};

private:
	struct Job {
		std::atomic<bool> cancel{ false };
		std::atomic<uint64_t> bytes{ 0 };
		std::mutex mutex;
		std::string current; // the folder being walked
		bool force = false;
	};

	bool build();
	void start_scan(bool force);
	void cancel_scan();
	void scan_done(const std::shared_ptr<Job>& job);
	void save_cache();
	void rebuild();          // the rows from the list, the facts, the cache and the sessions' activity
	void fill();             // the table, the treemap, the side panel, the header
	void fill_table();
	void fill_map();
	void fill_header();
	void update_progress();
	void zoom(const std::string& id);
	void select_row(int index, unsigned modifiers);
	void toggle_check(int index);
	std::vector<std::string> selection() const; // the checked rows, else the selected one
	void open_selected();
	void reveal_selected();
	void close_selected(bool ask);
	int color_of(const std::string& id) const;

	std::unique_ptr<ModalPanel> modal_;
	std::unique_ptr<RichList> list_, head_, side_;
	std::unique_ptr<SizeTreemap> map_;
	Rid root_ = R_INVALID_ID, filter_ = R_INVALID_ID, sort_box_ = R_INVALID_ID, count_ = R_INVALID_ID;
	Rid updated_ = R_INVALID_ID, refresh_ = R_INVALID_ID, back_ = R_INVALID_ID, more_ = R_INVALID_ID;
	Rid map_title_ = R_INVALID_ID, map_hint_ = R_INVALID_ID, side_title_ = R_INVALID_ID, side_sub_ = R_INVALID_ID;
	Rid stat_total_ = R_INVALID_ID, stat_worktrees_ = R_INVALID_ID, stat_sessions_ = R_INVALID_ID, stat_count_ = R_INVALID_ID;
	Rid open_ = R_INVALID_ID, close_ = R_INVALID_ID, reveal_ = R_INVALID_ID;

	std::vector<wsman::Row> all_;   // every workspace
	std::vector<wsman::Row> rows_;  // shown: filtered, sorted
	wsman::Stats stats_;
	wsman::Sort sort_ = wsman::Sort::Active;
	std::set<std::string> checked_;
	std::string anchor_;            // Shift+click's start
	std::string zoom_;              // the workspace the treemap shows ("" all)
	size_t side_limit_ = 12;
	struct SideItem {
		std::string label;
		uint64_t bytes = 0;
		bool muted = false;
		std::string key;
	};
	std::vector<SideItem> side_items_;
	bool filling_ = false;

	std::map<std::string, Facts> facts_;
	bool facts_read_ = false;
	wssize::Cache cache_;
	bool cache_loaded_ = false, cache_dirty_ = false;
	std::shared_ptr<Job> job_;
	Timer progress_timer_, activity_timer_;
	bool testing_ = false;
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace ed
