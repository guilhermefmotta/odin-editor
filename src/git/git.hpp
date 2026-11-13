// Git: status (badges in the explorer, branch in the status bar), Git Studio in the
// sidebar (layout: git_diff_conflict_resolver): stage / unstage / discard, commit,
// diff, branches, remotes, conflict resolution. Every git command runs on a
// worker thread through one serial queue, so two commands never overlap.
#pragma once

#include "app/module.hpp"
#include "core/raven.hpp"
#include "core/process.hpp"
#include "git/git_model.hpp"

#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace ed {

namespace fs = std::filesystem;

class GitStudio;
class DiffView;
class ConflictView;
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
	const gitmodel::RepoStatus& status() const { return status_; }
	const std::vector<gitmodel::Commit>& commits() const { return commits_; }
	bool in_repo() const { return !root_.empty(); }

	// operations on paths relative to the repository root; each refreshes when done
	void stage(std::vector<std::string> paths);
	void unstage(std::vector<std::string> paths);
	void discard(std::vector<std::string> tracked, std::vector<std::string> untracked); // asks first
	void stage_all();
	void unstage_all();
	void commit(const std::string& message);
	void checkout(const std::string& branch, bool remote);
	void fetch();
	void pull();
	void push();
	void merge_continue();
	void merge_abort();
	void load_branches(std::function<void(std::vector<gitmodel::Branch>)> done);

	void open_diff(const std::string& path, bool staged, bool untracked);
	void open_conflicts(const std::string& path);
	void blame_current_line();

	fs::path absolute(const std::string& repo_path) const { return root_ / fs::path(repo_path); }

	// runs `git args...` in the repository on the queue; `done` runs on the UI thread
	void run(std::vector<std::string> args, std::function<void(const ProcessResult&)> done, std::string input = {});
	// a command that changes the repository: reports, reloads what changed on disk, refreshes
	void run_mutation(std::vector<std::string> args, std::string what);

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
	gitmodel::RepoStatus status_;
	std::vector<gitmodel::Commit> commits_;
	std::deque<Job> queue_;
	bool running_ = false;
	bool refresh_queued_ = false, refresh_again_ = false;
	int generation_ = 0;
	fs::path last_folder_;
	fs::path pinned_; // a root chosen in Git Studio; empty: follow the current file
	Rid repo_menu_ = R_INVALID_ID;
	fs::path target_folder() const;
	// worker results check it before touching the module after shutdown
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);

	std::unique_ptr<GitStudio> studio_;
	std::unique_ptr<DiffView> diffs_;
	std::unique_ptr<GitHistory> history_;
	std::unique_ptr<GitBlame> blame_;
	std::unique_ptr<ChangeGutter> gutter_;
	std::unique_ptr<ConflictView> conflicts_;
};

} // namespace ed
