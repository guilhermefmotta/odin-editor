// Each workspace's own changes (workspace/change_ledger), so workspaces of WORKSPACES that share
// folders (~/dev in two of them, each with its own AI sessions) do not see each other's work.
//
// It records, per workspace, the files it changed (paths) and their baselines (the content before
// its first change, compressed, content-addressed, only for touched files: <config>/
// workspace-changes/<id>.json and <id>/<hash>.z). Sources: every AI session's stream (its edit
// tools before / after; its shell commands, through the git status of its repositories and the
// index's other files under its folders, compared around the call), and the editor's saves, new
// files, deletes and renames while the workspace is shown.
//
// "Workspace: Show Changes…" (the WORKSPACES row's menu, the palette): a sheet with the workspace's
// files and their diffs against the baselines, in git folders and others alike; Mark Reviewed (kept,
// shown reviewed, out of the pending count until it changes again) / Forget (out of the ledger). When another workspace shares a folder with the one shown, the git views (Git Studio,
// its Stage All / Commit, the explorer's badges, a session's GIT CHANGES) list its own files, the
// rest under "Other changes (N)", which can be claimed ("Add to This Workspace").
//
// It also holds what a session of a workspace not shown asked to show (a file, a diff, a review,
// a question): queued on its workspace and shown when the user switches to it.
#pragma once

#include "app/module.hpp"
#include "core/raven.hpp"
#include "workspace/change_ledger.hpp"
#include "workspace/folder_snapshot.hpp"

#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace ed {

namespace engine {
struct Event;
}
namespace session {
class AgentSession;
class ChangesTree;
}
class ModalPanel;
class WorkspaceReview;

namespace fs = std::filesystem;

// files and diffs for the views of the ledger (any thread)
namespace wsfiles {
// a file's content when it is a regular file small enough to keep (nullopt: absent; `too_big`: there but not read)
std::optional<std::string> read_small(const fs::path& path, bool* too_big = nullptr);
// a unified diff of two texts (libgit2, no repository), `shown` its path; its +/- counts
std::string unified(const std::optional<std::string>& before, const std::optional<std::string>& after, const std::string& shown, int* added = nullptr,
	int* removed = nullptr);
// a file's modification time (ms since the epoch, -1 when not there) and size
int64_t mtime_ms(const fs::path& path, uintmax_t* size = nullptr);
} // namespace wsfiles

class WorkspaceChanges : public Module {
public:
	explicit WorkspaceChanges(EditorApp& app);
	~WorkspaceChanges() override;
	void init() override;
	void shutdown() override;

	// ---- the ledgers ----
	const wsledger::Ledger& ledger(const std::string& workspace);
	// the shown workspace shares a folder with another: the git views list its own changes only
	bool isolating() const { return isolating_; }
	// `path` (absolute) is one of the shown workspace's changes (a folder: holds one)
	bool mine(const fs::path& path) const;
	// a repository's status split by the shown workspace's ledger (not isolating: all of it is "mine")
	wsledger::Split split(const fs::path& repo_root, const std::vector<gitmodel::StatusEntry>& entries) const;
	// a session's workspace shares a folder with another (its GIT CHANGES list its own files)
	bool isolating_for(const std::string& session_key) const;
	bool in_workspace_of(const std::string& session_key, const fs::path& path) const;
	// told on the UI thread when a ledger changed, or what is isolated (the views filter again)
	void on_changed(std::function<void()> listener) { listeners_.push_back(std::move(listener)); }
	// the list of workspaces, or the one shown, changed (WorkspacesPanel)
	void workspaces_changed();

	// ---- the editor's own changes (the shown workspace's) ----
	// before the editor writes / deletes `path`: its content now is the baseline when it is new to the ledger
	void editor_before(const fs::path& path);
	// it was written / created / deleted: back to its baseline goes, else recorded
	void editor_after(const fs::path& path);
	void editor_created(const fs::path& path);
	// a file or a folder renamed / deleted by the explorer (before it happens: its files' baselines)
	void editor_removing(const fs::path& path);
	void editor_renamed(const fs::path& from, const fs::path& to);

	// ---- a bot's changes written by the editor for it (a run in a worktree applied: flow/flow_worktree) ----
	// recorded in `workspace`'s ledger ("" the shown one) as `session`'s, of the bot `bot` (its id), not the editor's
	void bot_before(const std::string& workspace, const fs::path& path, const std::string& session, const std::string& bot);
	void bot_after(const std::string& workspace, const fs::path& path, const std::string& session, const std::string& bot);

	// ---- the user ----
	// a change of another workspace or made outside Odin becomes the shown one's (its baseline: git HEAD, else none)
	void claim(const std::vector<fs::path>& paths);
	// out of the shown workspace's ledger (Forget)
	void forget(const std::vector<fs::path>& paths);
	// reviewed ("Viewed", kept until the file changes again) on / off: a worker reads their stamps
	void mark_viewed(const std::vector<fs::path>& paths, bool on);
	// the same with the stamp known (the review read it)
	void set_viewed(const std::string& workspace, const std::string& path, const std::string& stamp, bool on);
	// a baseline kept by the store (any thread)
	std::optional<std::string> baseline(const std::string& workspace, const std::string& hash) const;
	// an entry put back as it was (an undone revert) with its baseline content
	void restore_entry(const std::string& workspace, const wsledger::Entry& entry, const std::optional<std::string>& baseline);
	// a workspace closed: its ledger, its baselines and what its sessions asked go (files and memory)
	void forget_workspace(const std::string& workspace);
	// a folder taken out of a workspace: its changes leave the workspace's ledger (but those in the folders
	// it keeps, `remaining`), their baselines with them
	void folder_left(const std::string& workspace, const std::string& folder, const std::vector<std::string>& remaining);
	// the workspaces of the list sharing a folder with `workspace`
	std::vector<std::string> sharing(const std::string& workspace) const;
	// a ledger as it is on disk now too (another window may have written it): what this window did
	// not change comes from the disk
	const wsledger::Ledger& fresh_ledger(const std::string& workspace);
	// the ledgers another window wrote since this one read them (their file's time moved) read again
	// and merged (the rows' counts, the views follow); a stat per ledger: on a timer and when the
	// window comes back
	void reload_changed();
	// another workspace's revert changed `path`: its entry's baseline becomes `content` (its own
	// changes stay its own), and it leaves when the file is that again
	void rebase_baseline(const std::string& workspace, const std::string& path, const std::string& content);
	// two writers in conflict (B3c): a second session wrote a file while another one was still editing
	// it (in this workspace or another sharing the folder), not resolved yet; every workspace's
	struct Conflict {
		std::string workspace, path;  // the ledger it is in, the file (absolute)
		std::string session, bot;     // B: who wrote it last
		std::string with, with_bot;   // A: who it overlapped with (with_bot "" not of this ledger)
		std::string with_workspace;   // A's workspace ("" the same one)
		int64_t since = 0;            // ms since the epoch
	};
	std::vector<Conflict> conflicts();
	// two writers' conflict of `path` resolved (workspace/conflict_sheet): what was chosen, kept in its entry
	void resolved(const std::string& workspace, const std::string& path, const std::string& summary);
	// ---- Odin's own merges of two writers (workspace/conflict_resolver) ----
	// a content kept in `workspace`'s store: its blob ("" not kept)
	std::string put_blob(const std::string& workspace, const std::string& content);
	// `path` written with `content` as a change of `workspace` (shown or not: its ledger records it as the
	// editor's, unreviewed); false when it could not be written
	bool write_file(const std::string& workspace, const std::string& path, const std::string& content);
	// the conflict merged (`merge`), resolved as `summary`; the file to review again
	void set_merge(const std::string& workspace, const std::string& path, const wsledger::Merge& merge, const std::string& summary);
	// the merge undone: the conflict open again
	void undo_merge(const std::string& workspace, const std::string& path);
	// a writer out of the entry (a resolver whose attempt was put back)
	void drop_writer(const std::string& workspace, const std::string& path, const std::string& session);
	// the sheet of the shown workspace's changes
	void show();
	// the review of the shown workspace's changes (workspace/workspace_review)
	WorkspaceReview& review() { return *review_; }

	// ---- sessions of a workspace not shown ----
	// what `session_key` asks to show (`what`: "open_file a.txt") runs now when its workspace is the one
	// shown; else it is queued there (true) and runs when the user switches to it
	bool defer(const std::string& session_key, const std::string& what, std::function<void()> action);
	size_t waiting(const std::string& workspace) const;
	// the session belongs to a workspace of the list that is not the one shown
	bool in_background(const std::string& session_key) const;
	// the shown workspace changed: what its sessions asked meanwhile runs now
	void run_waiting(const std::string& workspace);

	// EDITOR_RUN "changes:dump", "changes:show", "changes:forget:<path>", "changes:claim:<path>", "changes:diff:<n>"
	void test(const std::string& what);

	// an edit of `path` by this writer (AgentSession::writer_key) is on its way: called, not answered yet
	bool edit_in_flight(const std::string& path, const std::string& writer) const;

private:
	struct Store;
	struct Command; // a shell command of a session at work
	void on_session_event(const session::AgentSession& s, const engine::Event& e);
	void tool_started(const session::AgentSession& s, const std::string& workspace, const std::string& id, const std::string& name, const Json& input);
	void tool_result(const session::AgentSession& s, const std::string& workspace, const std::string& id, const Json& result);
	void command_started(const session::AgentSession& s, const std::string& workspace, const std::string& id, const std::string& line = {});
	void command_finished(const std::string& id);
	// what it changed: its repositories through git, its folders outside git against the look taken when it started
	void finish_command(std::shared_ptr<Command> cmd, int64_t end);
	void commands_of_session_finished(const std::string& session_key);
	// an edit tool's result came (or its turn ended): its files leave the ledger when they are their baseline again
	void edit_finished(const std::string& id);
	void edits_of_session_finished(const std::string& session_key);
	std::string workspace_of_session(const std::string& key) const;
	std::string bot_of(const std::string& session) const; // its bot's id ("" none)
	fs::path tool_path(const session::AgentSession& s, const Json& input) const;
	// the baseline of `path` read now (UI thread: a small read), recorded when the path is new
	void record_now(const std::string& workspace, const fs::path& path, wsledger::Origin origin, const std::string& session, const std::string& tool,
		const std::string& bot = {});
	// a content known to be the one before the change (nullopt: the file did not exist)
	void record_content(const std::string& workspace, const fs::path& path, wsledger::Origin origin, const std::optional<std::string>& before,
		const std::string& session, const std::string& tool, bool correct, const std::string& bot = {});
	// the entries back at their baseline leave (a worker reads the files)
	void check_back(const std::string& workspace, std::vector<std::string> paths);
	void changed(const std::string& workspace);
	void save_soon();
	void save_now();
	void refresh_isolation();
	// the sheet
	bool build();
	void fill();
	void show_diff(const std::string& path, bool other);
	std::string active() const;

	std::unique_ptr<Store> store_;
	std::unique_ptr<WorkspaceReview> review_;
	std::map<std::string, wsledger::Ledger> ledgers_; // loaded on first use
	std::map<std::string, wsledger::Ledger> saved_;   // each as this window last read / wrote it (merged on write)
	std::set<std::string> dirty_;                      // ledgers to write
	std::map<std::string, std::unique_ptr<Command>> commands_; // session key + '\n' + tool id -> a command at work
	struct PendingEdit {
		std::string workspace, session;
		std::vector<std::string> paths;
		std::map<std::string, std::optional<std::string>> before; // path -> the file as the edit found it
	};
	std::map<std::string, PendingEdit> edits_; // session key + '\n' + tool id -> an edit tool recorded, its result not come yet
	struct Waiting {
		std::string what;
		std::function<void()> action;
		std::string session; // who asked (the activity model counts it as needing the user)
	};
	void publish_waiting(); // how many per session, to the activity model (src/activity)
	std::map<std::string, std::vector<Waiting>> waiting_; // workspace -> what its sessions asked
	std::vector<std::function<void()>> listeners_;
	bool isolating_ = false;
	std::string isolated_for_; // the workspace isolating_ was computed for
	Timer save_timer_, notify_timer_;
	Timer finish_timer_; // commands ended before the look taken when they started was done
	Timer watch_timer_;  // reload_changed now and then
	std::map<std::string, int64_t> disk_mtime_; // each ledger file's time as this window last read / wrote it
	std::vector<std::pair<std::shared_ptr<Command>, int64_t>> finishing_;
	// the looks of folders outside git, shared by the commands starting / ending within a moment (wssnap::Looks)
	std::shared_ptr<wssnap::Looks> looks_ = std::make_shared<wssnap::Looks>();
	// the commands that finished lately (and those at work: commands_), for wsledger::writer_of
	std::vector<wsledger::Span> finished_spans_;
	std::vector<wsledger::Span> spans_now() const;
	bool started_ = false;
	// the sheet
	std::unique_ptr<ModalPanel> modal_;
	Rid root_ = R_INVALID_ID;
	std::unique_ptr<session::ChangesTree> tree_;
	struct Row {
		std::string path; // absolute
		bool other = false;
		char state = 'M';
		int added = 0, removed = 0;
		bool viewed = false;
	};
	std::vector<Row> rows_;
	int fill_generation_ = 0;
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace ed
