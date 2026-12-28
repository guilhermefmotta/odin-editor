// "Workspace: Review Changes": a tab to review what the shown workspace changed, like a pull
// request without git (the change ledger knows what changed and the content before: git folders
// and others alike, ~/dev with many services).
//
// Left: the files grouped by service (the top folder under the workspace's root), their +/-
// counts, reviewed checks, pending comments, "3/10 reviewed"; a text filter on paths and one on
// who changed them (the bots, the commands, the user, one session). Right: every diff stacked in
// one LinePane (diff_view's rows, fed baseline <-> now), each file under a bar that folds it; the
// list follows the scroll and the scroll follows the list.
//
// "Viewed" is kept in the ledger and resets by itself when the file changes again. A hunk or a
// whole file goes back to its baseline (a created file is deleted, a deleted one comes back),
// never over unsaved edits of an open tab; "Undo Revert" puts the last one back (this session).
// Comments on lines or hunks collect per review; "Send" gives each session that made a change its
// own as one message (file:line ranges, the quoted diff lines), the editor's changes to the
// workspace's session in front.
//
// Cheap: the counts come from one pass on a worker, a diff's text only for the files scrolled
// into view (on a worker, cached by baseline and the file's time and size); a big diff shows its
// first lines and "Show all".
#pragma once

#include "git/diff_model.hpp"
#include "git/line_pane.hpp"
#include "workspace/change_ledger.hpp"
#include "workspace/review_model.hpp"

#include <Raven.h>

#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace ed {

class EditorApp;
class WorkspaceChanges;
namespace session {
class ChangesTree;
}

class WorkspaceReview {
public:
	WorkspaceReview(EditorApp& app, WorkspaceChanges& changes);
	~WorkspaceReview();
	WorkspaceReview(const WorkspaceReview&) = delete;
	WorkspaceReview& operator=(const WorkspaceReview&) = delete;
	void init(); // commands

	// the tab (made, or brought to front) for the shown workspace; `path` (absolute): scrolled there
	void open(const std::string& path = {});
	bool is_open() const;
	// the ledger or the workspace shown changed: the files read again (the open tab only)
	void refresh();

	// a workspace closed: the review it kept (comments, reverts to undo) goes
	void forget_workspace(const std::string& id) { kept_.erase(id); }

	// EDITOR_RUN "review:<what>": open, dump, file:<n>, next, prev, nexthunk, prevhunk, viewed,
	// select:<a>:<b> (rows of the cursor's file from its bar), comment:<text>, send, revert-hunk[:<n>],
	// revert-file, undo, filter:<text>, who:<all|bots|commands|me|session:<key>>, collapse, expand, showall
	void test(const std::string& what);

private:
	struct Diffed {
		diffmodel::Diff diff;
		std::string note; // "" a diff; else why there is none
		// per hunk: "" this workspace's, else the workspace sharing the folder whose change it is
		// (wsreview::hunk_owners: dimmed, out of the counts, not reverted from here)
		std::vector<std::string> owners;
	};
	struct File {
		wsledger::Entry entry;
		wsreview::Place place;
		char state = 'M'; // M, A (created), D (deleted), ? (no baseline kept)
		int added = 0, removed = 0;
		std::string stamp, key; // what it is now (viewed), the cache key (baseline + time + size)
		bool viewed = false, exists = false;
		bool collapsed = false, show_all = false, loading = false;
		std::shared_ptr<const Diffed> diffed;
		std::vector<std::string> others; // the workspaces whose hunks are in its diff (named on its bar)
	};
	enum class RowKind { File, Line, Info, More, Note, Gap };
	struct Ref {
		int file = -1;    // index in files_
		int line = -1;    // RowKind::Line: index in its diff's lines
		RowKind kind = RowKind::Gap;
		int comment = -1; // RowKind::Note: index in comments_
	};
	// another workspace's entry for the same file (a workspace sharing a folder with this one)
	struct Sibling {
		std::string id, name;
		wsledger::Entry entry;
		std::optional<std::string> baseline; // Base::Blob: its content (nullopt: gone)
	};
	struct Stash { // a revert, to undo
		std::string path;
		std::optional<std::string> content; // the file before the revert (nullopt: it was not there)
		wsledger::Entry entry;
		std::optional<std::string> baseline;
		std::string what;
		std::vector<Sibling> siblings; // their entries before the revert rebased their baselines
	};

	bool build();
	void forget_tab();
	// the files read again (a worker: counts, stamps), then shown
	void collect(const std::string& focus = {});
	// the rows of every shown file again (the view stays on the file it was on)
	void render();
	void update_list();
	void update_chrome();
	// the diffs of the files in view (and around it), on a worker
	void load_visible();
	std::vector<int> shown() const; // indices of files_ that pass the filters, in order
	int file_at(int row) const;
	int header_row(int file) const;
	void go_to_file(int file, bool select_in_list = true);
	void step_file(int step);
	void step_hunk(int step);
	void toggle_viewed(int file);
	void set_collapsed(int file, bool collapsed);
	void open_at_row(int row);
	void show_menu(int row, float x, float y);
	static void on_menu_item(Rid item, void* user_data);
	// the current file's hunk under the cursor (-1 none)
	int hunk_at_cursor(int& file) const;
	bool can_write(const File& f);
	// the other workspaces' entries for `path` (freshly read: another window may keep them)
	std::vector<Sibling> siblings_of(const std::string& path);
	// those whose changes may hold parts of this one's (see wsreview::overlaps_in_time), as the revert needs them
	std::vector<wsreview::OtherChange> overlapping(const wsledger::Entry& mine, const std::vector<Sibling>& siblings) const;
	// the file went from `before` to `after` (a revert here): the siblings' baselines follow; their old entries
	std::vector<Sibling> rebase_siblings(const std::string& path, const std::vector<Sibling>& siblings, const std::string& before,
		const std::optional<std::string>& after);
	void revert_hunk(int file, int hunk);
	void revert_file(int file, bool confirmed);
	void undo_revert();
	void after_write(const std::string& path);
	// a comment on the selection (or the cursor's hunk); `text` given (tests) or asked
	void comment(const std::optional<std::string>& text);
	void send_comments();
	std::string bot_name(const std::string& session_key) const;
	// who wrote a file: its bot, or every bot that did with its session's title ("Maestro (A1), Fixo (A2)")
	std::string writers_line(const wsledger::Entry& entry) const;
	std::string front_session() const;
	void fill_who();
	void sync_list_to_view();

	EditorApp& app_;
	WorkspaceChanges& changes_;
	Rid root_ = R_INVALID_ID;
	Rid title_ = R_INVALID_ID, progress_ = R_INVALID_ID, bar_ = R_INVALID_ID, filter_ = R_INVALID_ID, who_ = R_INVALID_ID, summary_ = R_INVALID_ID;
	Rid file_label_ = R_INVALID_ID, expand_ = R_INVALID_ID, send_ = R_INVALID_ID, undo_ = R_INVALID_ID, revert_hunk_ = R_INVALID_ID,
		revert_file_ = R_INVALID_ID, comment_ = R_INVALID_ID;
	std::unique_ptr<LinePane> pane_;
	std::unique_ptr<session::ChangesTree> tree_;
	Rid menu_ = R_INVALID_ID;
	std::vector<std::function<void()>> menu_actions_;

	std::string workspace_;  // the workspace reviewed
	std::vector<File> files_; // sorted by service, then path
	std::vector<Ref> refs_;   // per row of the pane
	std::vector<int> header_rows_; // per file: its bar's row (-1 not shown)
	std::vector<wsreview::Comment> comments_;
	std::vector<Stash> stash_;
	// the other workspaces' reviews while another one is shown (by workspace id)
	struct Kept {
		std::vector<wsreview::Comment> comments;
		std::vector<Stash> stash;
		wsreview::Filter filter;
	};
	std::map<std::string, Kept> kept_;
	std::map<std::string, std::shared_ptr<const Diffed>> cache_; // path + key -> its diff
	wsreview::Filter filter_state_;
	std::vector<std::string> who_sessions_; // the who combo's session items (index - 4)
	int generation_ = 0;
	int load_generation_ = 0;
	bool syncing_ = false;
	bool confirm_reverts_ = true; // tests answer for the user
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace ed
