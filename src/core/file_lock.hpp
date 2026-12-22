// An exclusive lock on a file, held by this process until release() or its end: the OS lets it go
// when the process dies (a crash, a kill, a window closed hard), so a lock file left behind never
// keeps the next launch out. POSIX: flock(LOCK_EX | LOCK_NB) on an fd kept open (close-on-exec, so
// a child never inherits it); Windows: the file opened for writing without FILE_SHARE_WRITE (a
// second writer gets a sharing violation), the handle kept. The holder's pid is written in the
// file for whoever looks (holder_pid), the lock itself is the open file, never its content.
#pragma once

#include <filesystem>

namespace ed {

class FileLock {
public:
	FileLock() = default;
	~FileLock();
	FileLock(const FileLock&) = delete;
	FileLock& operator=(const FileLock&) = delete;

	// true: this process holds it now (also when it held it already); false: another one does (or
	// the file cannot be made). The folder is made when missing.
	bool acquire(const std::filesystem::path& path);
	// acquire, tried again for at most `timeout_ms` (another process holds it for a short write)
	bool acquire_wait(const std::filesystem::path& path, int timeout_ms);
	// lets it go and removes the file (`remove_file`); nothing when not held
	void release(bool remove_file = true);
	bool held() const;
	const std::filesystem::path& path() const { return path_; }

	// the pid written in a lock file (0: none / unreadable), for a message
	static long long holder_pid(const std::filesystem::path& path);
	static long long this_pid();

private:
	std::filesystem::path path_;
#ifdef _WIN32
	void* handle_ = nullptr; // HANDLE; nullptr: not held
#else
	int fd_ = -1;
#endif
};

} // namespace ed
