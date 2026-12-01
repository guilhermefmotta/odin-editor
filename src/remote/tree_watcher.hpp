// Watches a folder tree without polling and reports what changed in it, coalesced: inotify on
// Linux (a watch per folder, new folders added as they appear), FSEvents on macOS,
// ReadDirectoryChangesW on Windows. The remote server's fs/watch and the LocalHost use it.
// Folders the skip predicate names (.git, node_modules...) are not watched on Linux and their
// changes are dropped elsewhere. The callback runs on the watcher's own thread.
#pragma once

#include "remote/fs_ops.hpp"

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace ed::remote {

class TreeWatcher {
public:
	using Callback = std::function<void(std::vector<Change>&& changes)>;

	TreeWatcher();
	~TreeWatcher(); // stops and joins
	TreeWatcher(const TreeWatcher&) = delete;
	TreeWatcher& operator=(const TreeWatcher&) = delete;

	// `root` absolute; recursive: the whole tree, else its direct children. Changes are gathered
	// for `coalesce_ms` after the first one and handed over together. False: cannot watch it.
	bool start(const std::string& root, bool recursive, std::function<bool(std::string_view)> skip_dir, Callback callback,
		int coalesce_ms = 100);
	void stop();

private:
	struct Impl;
	std::unique_ptr<Impl> impl_;
};

} // namespace ed::remote
