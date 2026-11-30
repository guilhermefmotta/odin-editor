#include "core/file_watcher.hpp"

#include <atomic>
#include <string>
#include <thread>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
#define ED_KQUEUE 1
#include <fcntl.h>
#include <sys/event.h>
#include <unistd.h>
#elif defined(__linux__)
#define ED_INOTIFY 1
#include <poll.h>
#include <sys/inotify.h>
#include <unistd.h>
#endif

namespace ed {

namespace fs = std::filesystem;

struct FileWatcher::Impl {
	std::thread thread;
	std::atomic<bool> stop{ false };
	bool running = false;
#if defined(_WIN32)
	HANDLE stop_event = nullptr;
#elif defined(ED_INOTIFY)
	int wake[2] = { -1, -1 };
#elif defined(ED_KQUEUE)
	int wake[2] = { -1, -1 };
#endif
};

FileWatcher::FileWatcher() : impl_(std::make_unique<Impl>()) {}

FileWatcher::~FileWatcher() { stop(); }

bool FileWatcher::watching() const { return impl_->running; }

#if defined(_WIN32)

bool FileWatcher::start(const fs::path& file, std::function<void()> on_change) {
	stop();
	const fs::path dir = file.parent_path();
	HANDLE handle = CreateFileW(dir.wstring().c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
		OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
	if (handle == INVALID_HANDLE_VALUE) return false;
	impl_->stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	impl_->stop = false;
	impl_->running = true;
	const std::wstring name = file.filename().wstring();
	impl_->thread = std::thread([this, handle, name, on_change = std::move(on_change)] {
		alignas(DWORD) char buffer[16384];
		OVERLAPPED overlapped{};
		overlapped.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
		while (!impl_->stop) {
			ResetEvent(overlapped.hEvent);
			if (!ReadDirectoryChangesW(handle, buffer, sizeof(buffer), FALSE,
					FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE, nullptr, &overlapped, nullptr))
				break;
			HANDLE waits[2] = { overlapped.hEvent, impl_->stop_event };
			if (WaitForMultipleObjects(2, waits, FALSE, INFINITE) != WAIT_OBJECT_0) {
				CancelIo(handle);
				break;
			}
			DWORD bytes = 0;
			if (!GetOverlappedResult(handle, &overlapped, &bytes, FALSE)) continue;
			if (bytes == 0) { // the buffer overflowed: something changed, maybe the file
				on_change();
				continue;
			}
			bool hit = false;
			for (char* p = buffer;;) {
				const auto* info = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(p);
				const std::wstring changed(info->FileName, info->FileNameLength / sizeof(WCHAR));
				if (_wcsicmp(changed.c_str(), name.c_str()) == 0) hit = true;
				if (info->NextEntryOffset == 0) break;
				p += info->NextEntryOffset;
			}
			if (hit) on_change();
		}
		CloseHandle(overlapped.hEvent);
		CloseHandle(handle);
	});
	return true;
}

void FileWatcher::stop() {
	if (!impl_->running) return;
	impl_->stop = true;
	SetEvent(impl_->stop_event);
	if (impl_->thread.joinable()) impl_->thread.join();
	CloseHandle(impl_->stop_event);
	impl_->stop_event = nullptr;
	impl_->running = false;
}

#elif defined(ED_INOTIFY)

bool FileWatcher::start(const fs::path& file, std::function<void()> on_change) {
	stop();
	const int fd = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
	if (fd < 0) return false;
	const std::string dir = file.parent_path().string();
	if (inotify_add_watch(fd, dir.c_str(), IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE | IN_DELETE | IN_MODIFY | IN_MOVED_FROM) < 0) {
		close(fd);
		return false;
	}
	if (pipe(impl_->wake) != 0) {
		close(fd);
		return false;
	}
	impl_->stop = false;
	impl_->running = true;
	const std::string name = file.filename().string();
	impl_->thread = std::thread([this, fd, name, on_change = std::move(on_change)] {
		alignas(inotify_event) char buffer[8192];
		while (!impl_->stop) {
			pollfd fds[2] = { { fd, POLLIN, 0 }, { impl_->wake[0], POLLIN, 0 } };
			if (poll(fds, 2, -1) < 0) continue;
			if (fds[1].revents) break;
			const ssize_t n = read(fd, buffer, sizeof(buffer));
			if (n <= 0) continue;
			bool hit = false;
			for (char* p = buffer; p < buffer + n;) {
				const auto* ev = reinterpret_cast<const inotify_event*>(p);
				if (ev->len > 0 && name == ev->name) hit = true;
				if (ev->mask & IN_Q_OVERFLOW) hit = true;
				p += sizeof(inotify_event) + ev->len;
			}
			if (hit) on_change();
		}
		close(fd);
	});
	return true;
}

void FileWatcher::stop() {
	if (!impl_->running) return;
	impl_->stop = true;
	const char c = 1;
	[[maybe_unused]] const ssize_t written = write(impl_->wake[1], &c, 1);
	if (impl_->thread.joinable()) impl_->thread.join();
	close(impl_->wake[0]);
	close(impl_->wake[1]);
	impl_->wake[0] = impl_->wake[1] = -1;
	impl_->running = false;
}

#elif defined(ED_KQUEUE)

bool FileWatcher::start(const fs::path& file, std::function<void()> on_change) {
	stop();
	const int kq = kqueue();
	if (kq < 0) return false;
	const int dir_fd = open(file.parent_path().string().c_str(), O_EVTONLY);
	if (dir_fd < 0) {
		close(kq);
		return false;
	}
	if (pipe(impl_->wake) != 0) {
		close(dir_fd);
		close(kq);
		return false;
	}
	impl_->stop = false;
	impl_->running = true;
	const std::string path = file.string();
	impl_->thread = std::thread([this, kq, dir_fd, path, ignore_attrib = ignore_attrib_, on_change = std::move(on_change)] {
		// the folder (a rename over the file, a new file) and the file itself (written in place)
		int file_fd = -1;
		auto watch_file = [&] {
			if (file_fd >= 0) close(file_fd);
			file_fd = open(path.c_str(), O_EVTONLY);
			if (file_fd < 0) return;
			struct kevent change;
			EV_SET(&change, static_cast<uintptr_t>(file_fd), EVFILT_VNODE, EV_ADD | EV_CLEAR,
				NOTE_WRITE | NOTE_EXTEND | NOTE_DELETE | NOTE_RENAME | NOTE_ATTRIB, 0, nullptr);
			kevent(kq, &change, 1, nullptr, 0, nullptr);
		};
		struct kevent changes[2];
		EV_SET(&changes[0], static_cast<uintptr_t>(dir_fd), EVFILT_VNODE, EV_ADD | EV_CLEAR, NOTE_WRITE, 0, nullptr);
		EV_SET(&changes[1], static_cast<uintptr_t>(impl_->wake[0]), EVFILT_READ, EV_ADD, 0, 0, nullptr);
		kevent(kq, changes, 2, nullptr, 0, nullptr);
		watch_file();
		while (!impl_->stop) {
			struct kevent events[8];
			const int n = kevent(kq, nullptr, 0, events, 8, nullptr);
			if (n <= 0) continue;
			bool hit = false, wake = false;
			for (int i = 0; i < n; ++i) {
				if (static_cast<int>(events[i].ident) == impl_->wake[0]) wake = true;
				else if (!(ignore_attrib && static_cast<int>(events[i].ident) != dir_fd && (events[i].fflags & ~static_cast<unsigned>(NOTE_ATTRIB)) == 0)) hit = true;
			}
			if (wake) break;
			if (hit) {
				watch_file(); // a replaced file is another inode
				on_change();
			}
		}
		if (file_fd >= 0) close(file_fd);
		close(dir_fd);
		close(kq);
	});
	return true;
}

void FileWatcher::stop() {
	if (!impl_->running) return;
	impl_->stop = true;
	const char c = 1;
	[[maybe_unused]] const ssize_t written = write(impl_->wake[1], &c, 1);
	if (impl_->thread.joinable()) impl_->thread.join();
	close(impl_->wake[0]);
	close(impl_->wake[1]);
	impl_->wake[0] = impl_->wake[1] = -1;
	impl_->running = false;
}

#else

bool FileWatcher::start(const fs::path&, std::function<void()>) { return false; }
void FileWatcher::stop() {}

#endif

} // namespace ed
