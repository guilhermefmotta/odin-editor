// The open folder, its file index and the recent files.
//
// The index is built on a worker thread and handed to the UI thread, so a
// large tree never blocks a frame. A generation number drops the result of a
// scan made for a folder that is no longer open.
#pragma once

#include "app/module.hpp"

#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace ed {

namespace fs = std::filesystem;

struct IndexEntry {
	std::string path; // relative, '/' separators
	bool is_dir = false;
	int depth = 0;
};

class Workspace : public Module {
public:
	static constexpr size_t kMaxEntries = 200000;
	static constexpr size_t kMaxRecents = 50;

	using Module::Module;
	void init() override;

	void open_folder(const fs::path& path);
	// asks for a folder (the system dialog) and opens it
	void choose_folder();
	const fs::path& folder() const { return folder_; }
	bool has_folder() const { return !folder_.empty(); }
	// path relative to the folder ('/' separators), or the whole path outside it
	std::string relative(const fs::path& path) const;
	fs::path absolute(std::string_view relative_path) const;

	// rescans in the background; listeners run on the UI thread when it is ready
	void reindex();
	bool indexing() const { return indexing_; }
	// folders and files, depth-first, folders before files; skipped folders not descended
	const std::vector<IndexEntry>& entries() const { return entries_; }
	// files only (for quick open, search in files)
	const std::vector<const IndexEntry*>& files() const { return files_; }
	void on_indexed(std::function<void()> listener) { listeners_.push_back(std::move(listener)); }

	// folders never descended (.git, node_modules, build...)
	static bool skipped_dir(std::string_view name);

	void touch_recent(const fs::path& path);
	const std::vector<std::string>& recents() const { return recents_; }

private:
	void load_recents();
	void save_recents() const;
	void switch_to_recent();

	fs::path folder_;
	std::vector<IndexEntry> entries_;
	std::vector<const IndexEntry*> files_;
	std::vector<std::function<void()>> listeners_;
	std::vector<std::string> recents_;
	int generation_ = 0;
	bool indexing_ = false;
};

} // namespace ed
