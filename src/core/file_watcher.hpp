// Tells when one file changes on disk, without polling: the folder that holds it
// is watched (writers often replace the file: write a temporary, rename it over),
// with kqueue on macOS / BSD, inotify on Linux, ReadDirectoryChangesW on Windows.
// The callback runs on the watcher's thread (post_ui from there); it may fire
// several times for one write: debounce on the UI side.
#pragma once

#include <filesystem>
#include <functional>
#include <memory>

namespace ed {

class FileWatcher {
	bool ignore_attrib_ = false;
public:
	FileWatcher();
	~FileWatcher(); // stops and joins the thread
	FileWatcher(const FileWatcher&) = delete;
	FileWatcher& operator=(const FileWatcher&) = delete;

	// watches `file` (its folder must exist; the file may not yet); false when the
	// platform cannot watch it (the caller then checks at other moments)
	bool start(const std::filesystem::path& file, std::function<void()> on_change);
	// a change of attributes only (an access time, macOS kqueue NOTE_ATTRIB) does not count: for
	// files whose content alone matters (.git/index: git reading it must not look like a change)
	void ignore_attributes(bool on) { ignore_attrib_ = on; }
	void stop();
	bool watching() const;

private:
	struct Impl;
	std::unique_ptr<Impl> impl_;
};

} // namespace ed
