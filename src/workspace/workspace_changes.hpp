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
// files and their diffs against the baselines, in git folders and others alike; Forget / Mark
// Reviewed. When another workspace shares a folder with the one shown, the git views (Git Studio,
// its Stage All / Commit, the explorer's badges, a session's GIT CHANGES) list its own files, the
// rest under "Other changes (N)", which can be claimed ("Add to This Workspace").
//
// It also holds what a session of a workspace not shown asked to show (a file, a diff, a review,
// a question): queued on its workspace and shown when the user switches to it.
#pragma once

#include "app/module.hpp"
#include "core/raven.hpp"
#include "workspace/change_ledger.hpp"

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

	// ---- the user ----
	// a change of another workspace or made outside Odin becomes the shown one's (its baseline: git HEAD, else none)
	void claim(const std::vector<fs::path>& paths);
	// out of the shown workspace's ledger (Forget, Mark Reviewed)
	void forget(const std::vector<fs::path>& paths);
	// reviewed ("Viewed", kept until the file changes again) on / off: a worker reads their stamps
	void mark_viewed(const std::vector<fs::path>& paths, bool on);
	// the same with the stamp known (the review read it)
	void set_viewed(const std::string& workspace, const std::string& path, const std::string& stamp, bool on);
	// a baseline kept by the store (any thread)
	std::optional<std::string> baseline(const std::string& workspace, const std::string& hash) const;
	// an entry put back as it was (an undone revert) with its baseline content
	void restore_entry(const std::string& workspace, const wsledger::Entry& entry, const std::optional<std::string>& baseline);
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

private:
	struct Store;
	struct Command; // a shell command of a session at work
	void on_session_event(const session::AgentSession& s, const engine::Event& e);
	void tool_started(const session::AgentSession& s, const std::string& workspace, const std::string& id, const std::string& name, const Json& input);
	void tool_result(const session::AgentSession& s, const std::string& workspace, const std::string& id, const Json& result);
	void command_started(const session::AgentSession& s, const std::string& workspace, const std::string& id);
	void command_finished(const std::string& id);
	void commands_of_session_finished(const std::string& session_key);
	std::string workspace_of_session(const std::string& key) const;
	fs::path tool_path(const session::AgentSession& s, const Json& input) const;
	// the baseline of `path` read now (UI thread: a small read), recorded when the path is new
	void record_now(const std::string& workspace, const fs::path& path, wsledger::Origin origin, const std::string& session, const std::string& tool);
	// a content known to be the one before the change (nullopt: the file did not exist)
	void record_content(const std::string& workspace, const fs::path& path, wsledger::Origin origin, const std::optional<std::string>& before,
		const std::string& session, const std::string& tool, bool correct);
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
	std::set<std::string> dirty_;                      // ledgers to write
	std::map<std::string, std::unique_ptr<Command>> commands_; // tool id -> a command at work
	struct Waiting {
		std::string what;
		std::function<void()> action;
	};
	std::map<std::string, std::vector<Waiting>> waiting_; // workspace -> what its sessions asked
	std::vector<std::function<void()>> listeners_;
	bool isolating_ = false;
	std::string isolated_for_; // the workspace isolating_ was computed for
	Timer save_timer_, notify_timer_;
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
