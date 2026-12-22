// The files of a workspace's folders as they are now (path, modification time, size), and what
// changed between two such looks: how a shell command's changes are found in folders that are no
// git repository (notes/, docs/ of ~/dev), whichever workspace the session belongs to (the one shown
// or one in the background: its own folders are looked at, not the window's index).
//
// A look skips the folders the file index skips (.git, node_modules, build...: file_index::
// skipped_dir) and the repositories given (their changes come from git), and stops at a number of
// files (a huge tree: what was seen is compared, nothing is reported deleted past the cut).
//
// take() reads the disk (a worker calls it): one stat per file where the platform's directory listing
// caches it (a directory_entry refreshed once); compare() is pure. Unit-tested in tests/unit_change_ledger.cpp.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <condition_variable>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace ed::wssnap {

struct Stamp {
	int64_t mtime = 0; // ms since 1970 (as a file's time compares with the system clock)
	uintmax_t size = 0;
	bool operator==(const Stamp&) const = default;
};

struct Snapshot {
	std::map<std::string, Stamp> files; // absolute paths, '/' separators
	bool complete = true;               // false: the look stopped at its limit
};

// A look being taken or done, shared: the commands of a session (or of several workspaces on the same
// folders) that start within a moment of each other use one look of their folders instead of walking
// up to max_files each; the look a finished command took serves as the "before" of one starting right
// after it, and one begun after a command ended serves as its "after".
class Look {
public:
	explicit Look(int64_t begun_ms) : begun_ms_(begun_ms) {}
	int64_t begun_ms() const { return begun_ms_; } // when its walk began (ms since 1970)
	bool ready() const;
	// ready within `ms` (another worker takes it); false: not yet (the caller walks itself: no worker
	// ever waits for long on another)
	bool wait_for(int ms) const;
	void set(Snapshot snapshot); // the walk is done (the taker's worker)
	const Snapshot& snapshot() const; // only once ready()

private:
	const int64_t begun_ms_;
	mutable std::mutex mutex_;
	mutable std::condition_variable done_;
	bool ready_ = false;
	Snapshot snapshot_;
};

// the recent looks by folders (any thread); a look older than kKeepMs is forgotten
class Looks {
public:
	static constexpr int64_t kKeepMs = 10 * 1000;
	// the latest look of `key` begun in [from_ms, to_ms] (being taken, or done when `ready_only`); null: none
	std::shared_ptr<Look> find(const std::string& key, int64_t from_ms, int64_t to_ms, bool ready_only = false);
	void add(const std::string& key, std::shared_ptr<Look> look, int64_t now_ms);
	size_t size() const;
	// a command on these folders ended then: a look begun before it is no command's "before" any more
	// (it misses what that command did)
	void ended(const std::string& key, int64_t end_ms);
	int64_t last_end(const std::string& key) const;

private:
	mutable std::mutex mutex_;
	std::map<std::string, std::vector<std::shared_ptr<Look>>> by_key_;
	std::map<std::string, int64_t> ends_;
};
// the key of a look: its folders and the repositories it leaves out
std::string look_key(const std::vector<std::string>& folders, const std::vector<std::string>& skip_roots);

// the files under `folders` (absolute), not under `skip_roots` (absolute: a repository inside), the
// folders `skip_dir` names (a name, not a path) left out, at most `max_files`
Snapshot take(const std::vector<std::string>& folders, const std::vector<std::string>& skip_roots,
	const std::function<bool(std::string_view)>& skip_dir, size_t max_files);

enum class Change { Added, Changed, Deleted };
struct Found {
	std::string path;
	Change change = Change::Changed;
	bool operator==(const Found&) const = default;
};
// What changed from `before` (taken when the command started) to `after` (when it ended), in path
// order: a file that is new (Added; Changed when `before` was cut short: it may have been there), one
// whose time or size moved, or that `before` saw already changed at or after `since_ms` (the look ran
// a moment after the command began), and one gone (Deleted; only when `after` is complete).
std::vector<Found> compare(const Snapshot& before, const Snapshot& after, int64_t since_ms);

// a file's modification time in ms since 1970 (-1: not there), as Stamp has it
int64_t mtime_ms(const std::filesystem::path& path, uintmax_t* size = nullptr);

} // namespace ed::wssnap
