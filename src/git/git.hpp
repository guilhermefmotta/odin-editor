// Git: status (badges in the explorer, branch in the status bar), Git Studio in the
// sidebar (layout: git_diff_conflict_resolver): stage / unstage / discard, commit,
// diff, branches, remotes, conflict resolution. Every git command runs on a
// worker thread through one serial queue, so two commands never overlap.
#pragma once

#include "core/file_watcher.hpp"
#include "core/raven.hpp"

#include "app/module.hpp"
#include "core/raven.hpp"
#include "core/process.hpp"
#include "git/git_model.hpp"
#include "git/status_engine.hpp"

#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace ed {

namespace fs = std::filesystem;

namespace remote {
class Host;
}

class GitStudio;
class DiffView;
class ConflictView;
class ConflictList;
class GitHistory;
class GitBlame;
class ChangeGutter;

class Git : public Module {
public:
	explicit Git(EditorApp& app);
	~Git() override;
	void init() override;
	void shutdown() override;

	// async: repository root, branch and status; updates the explorer, the status bar and Git Studio
	void refresh();
	// the current file moved to another root (another repository, maybe): follow it
	void follow_current();
	// several roots: the repository Git Studio shows
	void choose_repo();
	const std::string& branch() const { return status_.branch; }
	const fs::path& repo_root() const { return root_; }
	// the focused repository's status; when another workspace shares a folder with the one shown,
	// only the shown workspace's own changes (workspace/workspace_changes: conflicts stay, they are everyone's)
	const gitmodel::RepoStatus& status() const { return status_; }
	// what that leaves out: other workspaces' changes, or made outside Odin ("Other changes")
	const std::vector<gitmodel::StatusEntry>& other_changes() const { return others_; }
	// the status as git has it, every change
	const gitmodel::RepoStatus& raw_status() const { return raw_status_; }
	// the shown workspace's ledger changed: status() again from raw_status()
	void refilter();
	// the merge / rebase / cherry-pick / revert in progress (kind None: none)
	const gitmodel::Operation& operation() const { return op_; }
	// "Merging develop → feature/x · 3 conflicts" ("" when nothing is in progress and no conflict)
	std::string operation_line() const;
	// opens the resolver on the first conflicted file (or `path`), closing Git Studio
	void resolve(const std::string& path = {});
	// the next conflicted file after `path`, "" when none is left
	std::string next_conflict(const std::string& path) const;
	// a file of the repository with conflicts (absolute path): its resolver opens instead of the editor
	bool open_if_conflicted(const fs::path& file);
	// shows the repository of `folder` (a worktree of the session...) and resolves its conflicts
	void resolve_in(const fs::path& folder);
	// the repository of `folder` (one of the workspace's, below a root too) shown by Git Studio and
	// the resolver; `then` runs once its status was read (open_git: the merge, the history...)
	void show_repo(const fs::path& folder, std::function<void()> then);
	// continue / abort the operation in progress (merge, rebase, cherry-pick, revert)
	void operation_continue();
	void operation_abort();
	void ask_claude();
	const std::vector<gitmodel::Commit>& commits() const { return commits_; }
	bool in_repo() const { return !root_.empty(); }

	// operations on paths relative to the repository root; each refreshes when done
	void stage(std::vector<std::string> paths);
	void unstage(std::vector<std::string> paths);
	void discard(std::vector<std::string> tracked, std::vector<std::string> untracked); // asks first
	void stage_all();
	void unstage_all();
	void commit(const std::string& message);
	// the composer's options: amend the last commit, add a Signed-off-by line, push after it
	void commit(const std::string& message, bool amend, bool signoff, bool then_push);
	void checkout(const std::string& branch, bool remote);
	void fetch();
	void pull();
	void push();
	void push_force();    // with lease, asks first; never main / master / develop
	void write_message(); // the commit message written by the default engine from what is staged
	fs::path target_folder() const;
	void merge_continue();
	void merge_abort();
	void load_branches(std::function<void(std::vector<gitmodel::Branch>)> done);

	void open_diff(const std::string& path, bool staged, bool untracked);
	void open_conflicts(const std::string& path);
	// the list of conflicted files (Accept Yours / Theirs, Merge…)
	void show_conflicts();
	void blame_current_line();

	fs::path absolute(const std::string& repo_path) const { return root_ / fs::path(repo_path); }

	// runs `git args...` in the repository on the queue; `done` runs on the UI thread
	void run(std::vector<std::string> args, std::function<void(const ProcessResult&)> done, std::string input = {});
	// a command that changes the repository: reports, reloads what changed on disk, refreshes
	void run_mutation(std::vector<std::string> args, std::string what);

	// ---- every repository of the workspace (git/status_engine) ----
	// the engine (shared: workers of other modules ask it for a repository's status)
	std::shared_ptr<gitstatus::Engine> engine() const { return engine_; }
	// the statuses known on the UI thread, by repository (gitstatus::key_of its root)
	const std::unordered_map<std::string, gitstatus::SnapshotPtr>& repo_statuses() const { return repos_; }
	gitstatus::SnapshotPtr repo_status(const fs::path& root) const;
	// told on the UI thread when statuses of repositories changed
	void on_repos_changed(std::function<void()> listener) { repos_listeners_.push_back(std::move(listener)); }
	// every repository again, gated (unchanged ones are kept); throttled
	void sweep_repos();
	// a file the editor wrote: its repository's status at once (the gate sees no edit deep in a tree)
	void file_changed(const fs::path& file);

	DiffView& diffs() { return *diffs_; }
	GitHistory& history() { return *history_; }
	GitBlame& blame() { return *blame_; }
	ChangeGutter& gutter() { return *gutter_; }

private:
	struct Job {
		std::function<void()> work; // worker thread
		std::function<void()> done; // UI thread
	};
	void enqueue(Job job);
	void start_next();
	void apply_status(const fs::path& root, gitmodel::RepoStatus status, std::vector<gitmodel::Commit> commits);
	void reload_clean_documents();
	std::string repo_relative_of_current(int* line) const;

	fs::path root_;
	gitmodel::RepoStatus status_, raw_status_;
	std::vector<gitmodel::StatusEntry> others_;
	// the shown workspace's own paths of the focused repository (relative), for Stage All / Commit
	std::vector<std::string> own_paths(bool staged_only) const;
	gitmodel::Operation op_;
	fs::path git_dir_;
	std::unique_ptr<FileWatcher> watcher_;
	fs::path watched_;
	// a remote repository's git folder, watched by its server
	std::shared_ptr<remote::Host> remote_watch_host_;
	uint64_t remote_watch_ = 0;
	void stop_remote_watch();
	Timer watch_timer_;
	std::string toasted_; // the operation a toast was shown for
	bool resolve_after_refresh_ = false;
	std::function<void()> after_refresh_; // show_repo's
	void update_operation_ui();
	std::vector<gitmodel::Commit> commits_;
	std::deque<Job> queue_;
	bool running_ = false;
	bool refresh_queued_ = false, refresh_again_ = false;
	int generation_ = 0;
	fs::path last_folder_;
	fs::path pinned_; // a root chosen in Git Studio; empty: follow the current file
	Rid repo_menu_ = R_INVALID_ID;
	void report_failure(const std::string& what, const ProcessResult& r);
	std::string failure_; // what "Fix with Bot" drafts
	fs::path failure_root_;
	void fix_failure();
	bool writing_ = false; // write_message is waiting for its answer
	// worker results check it before touching the module after shutdown
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);

	// the status engine: discovery, the gate, libgit2 on its workers; deltas reach the UI thread
	// through `pending_` (one post_ui for a burst of them)
	struct Pending {
		std::mutex mutex;
		std::vector<gitstatus::SnapshotPtr> list;
		bool posted = false;
	};
	std::shared_ptr<gitstatus::Engine> engine_;
	std::shared_ptr<Pending> pending_ = std::make_shared<Pending>();
	std::unordered_map<std::string, gitstatus::SnapshotPtr> repos_;
	std::vector<std::function<void()>> repos_listeners_;
	Timer sweep_timer_;
	double last_sweep_ = -1e9;
	int discovery_generation_ = 0;
	fs::path expanded_; // the focused repository: its untracked folders listed file by file
	void discover_repos();
	void apply_repo_deltas();
	void update_badges();
	// whether the shown workspace's ledger files exist (their A / M / D badges), checked on a worker
	// (a slow network folder never stalls the window): path key -> exists; a path not checked yet reads as there
	std::unordered_map<std::string, bool> ledger_exists_;
	bool exists_running_ = false, exists_again_ = false, from_exists_ = false;
	void check_ledger_exists(std::vector<std::string> paths);

	std::unique_ptr<GitStudio> studio_;
	std::unique_ptr<DiffView> diffs_;
	std::unique_ptr<GitHistory> history_;
	std::unique_ptr<GitBlame> blame_;
	std::unique_ptr<ChangeGutter> gutter_;
	std::unique_ptr<ConflictView> conflicts_;
	std::unique_ptr<ConflictList> conflict_list_;
};

} // namespace ed
