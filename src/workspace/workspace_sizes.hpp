// What the workspaces take on disk (the Workspaces table, workspace/workspace_manager): a folder's
// size walked on a worker (its files, the symlinks not followed), the git worktrees linked to the
// repositories found on the way, and the cache that keeps what was found between runs.
//
// A walk is cancellable (`cancel` read between entries: closing the table or Refresh stops it at
// once) and reports its progress (the bytes so far). A big tree (~/dev with many services, their
// node_modules) takes a while: the table shows the cached sizes meanwhile and the walk's progress.
//
// Kept in <config>/workspace-sizes.json:
//   { "version": 1, "dirs": { "/dev/api": { "bytes": 123, "files": 4, "at": 1765960000000, "complete": true,
//       "top": [ { "name": "node_modules", "bytes": 100, "dir": true } ], "worktrees": ["/dev/api-wt"] } } }
//
// No UI: unit-tested in tests/unit_workspace_manager.cpp.
#pragma once

#include "core/json.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ed::wssize {

namespace fs = std::filesystem;

// a folder's top-level entry and what it takes
struct Item {
	std::string name;
	uint64_t bytes = 0;
	bool dir = false;
	bool operator==(const Item&) const = default;
};

struct DirSize {
	uint64_t bytes = 0;  // every regular file under it
	uint64_t files = 0;
	std::vector<Item> top; // its entries, biggest first (at most kMaxTop)
	// the linked worktrees of the repositories met on the way (the folder's own and those inside it),
	// '/' separators: they may be outside the folder (sized apart then)
	std::vector<std::string> worktrees;
	int64_t at = 0;        // when it was walked (ms since the epoch)
	bool complete = true;  // false: cancelled before the end (the numbers are a lower bound)
	bool operator==(const DirSize&) const = default;
};

constexpr size_t kMaxTop = 200;

// The folder walked (symlinks not followed, unreadable entries skipped); `cancel` set: it stops
// soon and returns what it found (complete false). `progress(bytes so far)` now and then.
DirSize scan(const fs::path& root, const std::atomic<bool>& cancel, const std::function<void(uint64_t)>& progress = {});

// The git folder of the repository `folder` is in (it or an ancestor has ".git": a folder, or a
// worktree's file naming its gitdir); nullopt when none
std::optional<fs::path> git_dir_of(const fs::path& folder);
// the repository's common git folder (a linked worktree's gitdir names it in "commondir")
fs::path common_dir(const fs::path& git_dir);
// The worktrees linked to a repository: <common git dir>/worktrees/*/gitdir name each one's ".git"
// file; its folder ('/' separators), those still on disk
std::vector<std::string> linked_worktrees(const fs::path& git_dir);

// paths without those inside another of them (the same folder once): sizes added up count each file once
std::vector<std::string> outermost(std::vector<std::string> paths);
// `path` is `root` or inside it ('/' separators; case ignored on macOS and Windows)
bool inside(std::string_view root, std::string_view path);

// "0 B", "512 B", "1.2 KB", "34 MB", "1.5 GB": 1000 based, as Finder and macOS storage count
std::string human(uint64_t bytes);

struct Cache {
	std::map<std::string, DirSize> dirs; // by path ('/' separators)
	bool operator==(const Cache&) const = default;
};
// a cached size still good (walked within `max_age_ms` and complete)
bool fresh(const DirSize& d, int64_t now_ms, int64_t max_age_ms);
Json to_json(const Cache& cache);
std::optional<Cache> parse(std::string_view text);

} // namespace ed::wssize
