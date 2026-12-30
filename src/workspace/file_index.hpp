// The scan behind the workspace index (Workspace::entries()) and its cache on disk.
//
// The scan goes breadth-first: the top-level folders and files of every root come
// first, then their children, so a partial result is already a usable tree. It hands
// its entries over in batches (every ~100 ms or few thousand entries) and stops when
// asked to (a newer scan replaced it).
//
// The cache keeps the last index of a workspace in the editor's config folder, so a
// big project shows its files at once when it is opened again; the scan then runs in
// the background and replaces it.
#pragma once

#include <atomic>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ed {

namespace fs = std::filesystem;

struct IndexEntry {
	std::string path; // as shown: relative to its root, "root-name/..." with several roots; '/' separators
	bool is_dir = false;
	int depth = 0;
	int root = 0; // index in Workspace::roots(); -1: a project of the explorer's "Claude" group
};

namespace file_index {

struct ScanRoot {
	fs::path path;
	std::string prefix;      // what the shown paths start with: "" or "name/" (several roots) or "/abs/path/"
	int root = 0;            // IndexEntry::root of its entries
	std::string root_entry;  // several roots: the root's own folder row ("name"), else empty
	int base_depth = 0;      // depth of the root's children
	bool no_links = false;   // symbolic links left out (plugins: a link may lead out of the root)
};

// folders never descended (.git, node_modules, build...): the index, search in files, the remote
// server's index, search and watcher
bool skipped_dir(std::string_view name);
// the names skipped_dir() takes (ripgrep's globs for the same folders)
std::vector<std::string_view> skipped_dirs();

// a batch of new entries; returns false to stop the scan
using Emit = std::function<bool(std::vector<IndexEntry>&& batch)>;

// Breadth-first over every root (folders before files in each folder, as files::list sorts),
// at most `max_entries`, skipping the folders `skip(name)` says. Batches go to `emit`; the
// last one may be empty. Returns the number of entries found.
size_t scan(const std::vector<ScanRoot>& roots, size_t max_entries, const std::function<bool(std::string_view)>& skip,
	const Emit& emit, double batch_seconds = 0.1, size_t batch_entries = 4000);
// The same, also leaving out the folders `skip_path(shown path)` says (the search scope's excluded
// folders, workspace/search_scope): their own row is listed, what is inside them is never read.
size_t scan(const std::vector<ScanRoot>& roots, size_t max_entries, const std::function<bool(std::string_view)>& skip,
	const std::function<bool(std::string_view)>& skip_path, const Emit& emit, double batch_seconds = 0.1, size_t batch_entries = 4000);

// the cache file of a workspace (its key: folder or .ced-workspace file)
fs::path cache_file(const fs::path& workspace_key);
bool save(const fs::path& file, const std::vector<IndexEntry>& entries);
std::optional<std::vector<IndexEntry>> load(const fs::path& file);

} // namespace file_index
} // namespace ed
