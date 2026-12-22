#include "core/file_lock.hpp"

#include <chrono>
#include <cstdlib>
#include <fstream>
#include <thread>
#include <iterator>
#include <string>

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace ed {

namespace fs = std::filesystem;

FileLock::~FileLock() { release(false); }

long long FileLock::this_pid() {
#ifdef _WIN32
	return static_cast<long long>(GetCurrentProcessId());
#else
	return static_cast<long long>(::getpid());
#endif
}

long long FileLock::holder_pid(const fs::path& path) {
	std::ifstream in(path, std::ios::binary);
	if (!in) return 0;
	const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	return std::atoll(text.c_str());
}

bool FileLock::held() const {
#ifdef _WIN32
	return handle_ != nullptr;
#else
	return fd_ >= 0;
#endif
}

bool FileLock::acquire(const fs::path& path) {
	if (held()) return true;
	std::error_code error;
	if (path.has_parent_path()) fs::create_directories(path.parent_path(), error);
	const std::string pid = std::to_string(this_pid()) + "\n";
#ifdef _WIN32
	HANDLE h = CreateFileW(path.wstring().c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (h == INVALID_HANDLE_VALUE) return false; // ERROR_SHARING_VIOLATION: another process holds it
	SetFilePointer(h, 0, nullptr, FILE_BEGIN);
	SetEndOfFile(h);
	DWORD written = 0;
	WriteFile(h, pid.data(), static_cast<DWORD>(pid.size()), &written, nullptr);
	FlushFileBuffers(h);
	handle_ = h;
#else
	// the file may be removed by its last holder between open and flock: locked, then checked to be
	// the one at the path still (else opened again)
	for (int attempt = 0; attempt < 4; ++attempt) {
		const int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
		if (fd < 0) return false;
		if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
			::close(fd);
			return false; // EWOULDBLOCK: another process holds it
		}
		struct stat opened {}, at_path {};
		if (::fstat(fd, &opened) != 0 || ::stat(path.c_str(), &at_path) != 0 || opened.st_ino != at_path.st_ino || opened.st_dev != at_path.st_dev) {
			::close(fd);
			continue;
		}
		if (::ftruncate(fd, 0) == 0) {
			const ssize_t n = ::pwrite(fd, pid.data(), pid.size(), 0);
			(void)n;
		}
		fd_ = fd;
		break;
	}
	if (fd_ < 0) return false;
#endif
	path_ = path;
	return true;
}

bool FileLock::acquire_wait(const fs::path& path, int timeout_ms) {
	const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
	while (!acquire(path)) {
		if (std::chrono::steady_clock::now() >= until) return false;
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	}
	return true;
}

void FileLock::release(bool remove_file) {
	if (!held()) return;
	std::error_code error;
#ifdef _WIN32
	CloseHandle(static_cast<HANDLE>(handle_));
	handle_ = nullptr;
	// (another process may have it open by now: then it stays, theirs)
	if (remove_file) DeleteFileW(path_.wstring().c_str());
#else
	// removed while still held, so no other process's file is ever removed
	if (remove_file) fs::remove(path_, error);
	::close(fd_);
	fd_ = -1;
#endif
	path_.clear();
}

} // namespace ed
