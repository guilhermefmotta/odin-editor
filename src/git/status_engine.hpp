// The status of every repository of the workspace (~/dev with 80 microservices), fast:
//
//  - discovery: the workspace folder and 1-2 levels below it scanned for .git (folder, or file of
//    a worktree / submodule); the list kept per workspace root in <config>/repo-index/<hash>.json,
//    so the next launch has it at once (and checks it again in the background);
//  - a gate: per repository the last-seen times of its git files (the git folder, index, HEAD,
//    the branch's ref, packed-refs) and of the work tree's top-level entries (node_modules,
//    target, build, dist, vendor, .gradle, out left out); unchanged, the last status is kept;
//  - the status itself in process with libgit2 (one git_repository per task, never shared between
//    threads), on a bounded pool of min(8, cores) std::jthread workers; untracked files listed
//    without walking into untracked folders unless the repository is "expanded" (the focused one);
//    .gitignore respected. A repository libgit2 cannot read as git would (sparse checkout, split
//    index, fsmonitor, a partial clone or other extension it refuses) goes to `git status`.
//
// Only STATUS, the branch and ahead / behind come from here; diff, log, commit, push... stay on
// the git command line. The engine knows no interface: the listener runs on a worker thread
// with the repositories whose status changed (the editor posts them to the UI thread).
#pragma once

#include "git/git_model.hpp"
#include "git/repo_files.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ed::gitstatus {

namespace fs = std::filesystem;
using gitfiles::RepoInfo;

// ---- discovery and its cache ----

// folders never descended when looking for repositories or stamping a work tree
bool skipped_dir(std::string_view name);
// `root` and its folders `depth` levels down holding a .git (sorted by path; a repository's own
// folders are looked into too: worktrees and clones kept inside one)
std::vector<RepoInfo> discover(const fs::path& root, int depth = 2);
// the cache of a workspace root: <config>/repo-index/<hash of the root>.json
fs::path index_file(const fs::path& config_dir, const fs::path& root);
std::optional<std::vector<RepoInfo>> load_index(const fs::path& config_dir, const fs::path& root);
bool save_index(const fs::path& config_dir, const fs::path& root, const std::vector<RepoInfo>& repos);
// every cached workspace root with its repositories (the workspaces opened before: the Odin
// Assistant finds a repository there with no folder open), sorted by root
struct IndexedRoot {
	fs::path root;
	std::vector<RepoInfo> repos;
};
std::vector<IndexedRoot> load_all_indexes(const fs::path& config_dir);

// ---- the gate ----

// a hash of the modification times (and sizes) that a change of status moves: the git folder,
// its index, HEAD, the branch's ref, packed-refs, the upstream's refs, .gitignore, the work
// tree's top-level entries. 0: the repository is gone.
uint64_t stamp(const RepoInfo& repo);

// ---- one status ----

enum class Backend { None, Libgit2, Cli };

struct StatusResult {
	bool ok = false;
	gitmodel::RepoStatus status;
	std::string head; // HEAD's commit (hex), "" on a branch with no commit yet
	Backend backend = Backend::None;
	std::string error; // why it failed (or why libgit2 was not used)
};

// libgit2: std::nullopt (with the reason in `why`) when it cannot read this repository as git would
std::optional<StatusResult> status_libgit2(const fs::path& root, bool recurse_untracked, std::string* why = nullptr);
// `git status --porcelain=v2 --branch -z` (and `rev-parse HEAD`)
StatusResult status_cli(const fs::path& root, bool recurse_untracked);
// libgit2, else the git command line
StatusResult status_of(const fs::path& root, bool recurse_untracked, bool allow_libgit2 = true);
// the processes the engine started (git status...), for the benchmark and the tests
uint64_t processes_started();

// the same status (the entries in order, the branch, upstream, ahead / behind)
bool same_status(const gitmodel::RepoStatus& a, const gitmodel::RepoStatus& b);
// the entries sorted as `git status --porcelain=v2` lists them: changed, then untracked
void sort_entries(gitmodel::RepoStatus& status);

// ---- the engine ----

struct Snapshot {
	RepoInfo repo;
	gitmodel::RepoStatus status;
	std::string head;
	Backend backend = Backend::None;
	bool ok = false;
	std::string error;
	bool expanded = false;  // untracked folders listed file by file
	uint64_t stamp = 0;     // the gate's value when it was computed
	uint64_t version = 0;   // grows each time the status changed
	std::chrono::steady_clock::time_point when{};
};
using SnapshotPtr = std::shared_ptr<const Snapshot>;

// a repository's key: its root, '/' separators, no trailing one
std::string key_of(const fs::path& root);

class Engine {
public:
	struct Options {
		unsigned workers = 0;       // 0: min(8, hardware threads)
		bool allow_libgit2 = true;  // false: the git command line only (benchmark, tests)
	};
	enum class Priority { High, Low };
	struct Stats {
		uint64_t computed = 0;   // statuses computed
		uint64_t gate_hits = 0;  // skipped: nothing moved since the last one
		uint64_t libgit2 = 0, cli = 0;
		uint64_t published = 0;  // snapshots handed to the listener (changed)
	};
	using Listener = std::function<void(const std::vector<SnapshotPtr>& changed)>;

	Engine();
	explicit Engine(Options options);
	~Engine(); // stops and joins the workers
	Engine(const Engine&) = delete;
	Engine& operator=(const Engine&) = delete;

	// told (on a worker thread) when repositories' statuses changed
	void set_listener(Listener listener);
	// the known repositories: those of `repos` (and the expanded one); the others are forgotten
	void set_repos(const std::vector<RepoInfo>& repos);
	void add_repo(const RepoInfo& repo);
	std::vector<RepoInfo> repos() const;
	// untracked folders listed file by file (the focused repository) or as one "dir/" entry
	void set_expanded(const fs::path& root, bool expanded);

	// a repository's status on a worker: High first (the focused one, a session's), Low for sweeps.
	// `force` skips the gate.
	void request(const fs::path& root, Priority priority, bool force);
	// every known repository, gated; those whose status is older than `max_age` (when > 0) are
	// computed again whatever the gate says (edits deep in a tree move no top-level time).
	// `done(changed)` runs on a worker once every one of them is through.
	void sweep(std::chrono::milliseconds max_age = std::chrono::milliseconds(0), std::function<void(bool changed)> done = {});
	// computed here, on the calling thread (a worker of the caller's): the repository is added
	// when unknown, the snapshot stored and published like the workers' ones
	SnapshotPtr refresh_now(const RepoInfo& repo, bool force);

	SnapshotPtr get(const fs::path& root) const;
	std::vector<SnapshotPtr> snapshots() const;
	Stats stats() const;
	// no request queued nor running
	bool idle() const;
	void wait_idle() const;
	unsigned worker_count() const { return static_cast<unsigned>(workers_.size()); }

private:
	struct Entry {
		RepoInfo repo;
		bool expanded = false;
		SnapshotPtr snap;
		uint64_t seq = 0; // the newest computation started
	};
	struct Sweep {
		std::atomic<int> left{ 0 };
		std::atomic<bool> changed{ false };
		std::function<void(bool)> done;
	};
	struct Task {
		std::string key;
		bool force = false;
		std::chrono::milliseconds max_age{ 0 };
		std::shared_ptr<Sweep> sweep;
	};
	void enqueue(Task task, Priority priority);
	void work(std::stop_token stop);
	// computes one repository; returns whether its status changed
	bool run(const std::string& key, bool force, std::chrono::milliseconds max_age, SnapshotPtr* out);
	void finish_sweep(const std::shared_ptr<Sweep>& sweep, bool changed);

	Options options_;
	mutable std::mutex mutex_;
	mutable std::condition_variable_any wake_;
	mutable std::condition_variable_any idle_cv_;
	std::unordered_map<std::string, Entry> entries_;
	std::deque<Task> high_, low_;
	std::unordered_set<std::string> queued_;  // keys waiting in a queue (a request once)
	std::unordered_set<std::string> running_; // keys a worker computes now
	int busy_ = 0;
	Listener listener_;
	std::mutex listener_mutex_;
	std::atomic<uint64_t> computed_{ 0 }, gate_hits_{ 0 }, libgit2_{ 0 }, cli_{ 0 }, published_{ 0 };
	std::vector<std::jthread> workers_;
};

// A repository's branch ("HEAD" when detached, as `git rev-parse --abbrev-ref HEAD` says), its
// short HEAD, its conflicts and whether it is a linked worktree, computed now (forced) by the
// engine: for the session's change groups (no git process). std::nullopt: ask git.
struct HeadInfo {
	std::string branch, head;
	int conflicts = 0;
	bool worktree = false;
	std::string repo_name; // the repository's folder name (a worktree: its main checkout's)
};
std::optional<HeadInfo> head_info(Engine* engine, const fs::path& root);

} // namespace ed::gitstatus
