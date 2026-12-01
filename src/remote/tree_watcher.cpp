#include "remote/tree_watcher.hpp"

#include "core/files.hpp"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <mutex>
#include <thread>
#include <unordered_map>

#if defined(__linux__)
#include <poll.h>
#include <sys/inotify.h>
#include <unistd.h>
#elif defined(__APPLE__)
#include <CoreServices/CoreServices.h>
#include <dispatch/dispatch.h>
#include <limits.h>
#include <stdlib.h>
#elif defined(_WIN32)
#include <windows.h>
#endif

namespace ed::remote {

namespace {

namespace fs = std::filesystem;

// changes gathered between two deliveries: one entry per path, in the order first seen
class Pending {
public:
	void add(const std::string& path, Change::Type type) {
		if (auto it = index_.find(path); it != index_.end()) {
			Change::Type& had = changes_[it->second].type;
			// created then changed: still a creation; deleted then created again: a change
			if (had == Change::Type::Created && type == Change::Type::Changed) return;
			if (had == Change::Type::Deleted && type == Change::Type::Created) type = Change::Type::Changed;
			had = type;
			return;
		}
		index_.emplace(path, changes_.size());
		changes_.push_back({ path, type });
	}
	bool empty() const { return changes_.empty(); }
	std::vector<Change> take() {
		index_.clear();
		return std::exchange(changes_, {});
	}

private:
	std::vector<Change> changes_;
	std::unordered_map<std::string, size_t> index_;
};

// a path below root whose folders include a skipped one (the root's own parts do not count)
[[maybe_unused]] bool in_skipped(std::string_view root, std::string_view path, const std::function<bool(std::string_view)>& skip) {
	if (!skip || path.size() <= root.size()) return false;
	std::string_view rel = path.substr(root.size());
	while (!rel.empty() && rel.front() == '/') rel.remove_prefix(1);
	size_t start = 0;
	while (start < rel.size()) {
		size_t end = rel.find('/', start);
		if (end == std::string_view::npos) break; // the last part: the file itself
		if (skip(rel.substr(start, end - start))) return true;
		start = end + 1;
	}
	return false;
}

[[maybe_unused]] bool direct_child(std::string_view root, std::string_view path) {
	if (path.size() <= root.size() + 1) return path.size() == root.size();
	std::string_view rel = path.substr(root.size() + 1);
	return rel.find('/') == std::string_view::npos;
}

} // namespace

#if defined(__linux__)

struct TreeWatcher::Impl {
	int fd = -1;
	int wake[2] = { -1, -1 };
	std::thread thread;
	std::unordered_map<int, std::string> folders; // watch descriptor -> folder
	std::string root;
	bool recursive = true;
	std::function<bool(std::string_view)> skip;
	Callback callback;
	int coalesce_ms = 100;
	Pending pending;

	void add(const std::string& folder, bool report) {
		const uint32_t mask = IN_CREATE | IN_DELETE | IN_MODIFY | IN_CLOSE_WRITE | IN_MOVED_FROM | IN_MOVED_TO | IN_ATTRIB | IN_DELETE_SELF |
			IN_MOVE_SELF | IN_ONLYDIR | IN_EXCL_UNLINK;
		const int wd = inotify_add_watch(fd, folder.c_str(), mask);
		if (wd < 0) return; // out of watches (fs.inotify.max_user_watches) or gone: what is watched stays
		folders[wd] = folder;
		std::error_code error;
		for (fs::directory_iterator it(folder, fs::directory_options::skip_permission_denied, error), end; !error && it != end; it.increment(error)) {
			const std::string name = it->path().filename().string();
			std::error_code e;
			const bool dir = it->is_directory(e) && !it->is_symlink(e);
			const std::string path = folder + "/" + name;
			// a folder that appeared: what is already in it was created too (made before its watch)
			if (report) pending.add(path, Change::Type::Created);
			if (dir && recursive && !(skip && skip(name))) add(path, report);
		}
	}

	void run() {
		std::vector<char> buffer(64 * 1024);
		auto deadline = std::chrono::steady_clock::time_point::max();
		for (;;) {
			int timeout = -1;
			if (!pending.empty()) {
				const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
				timeout = static_cast<int>(std::max<long long>(0, left));
			}
			pollfd fds[2] = { { fd, POLLIN, 0 }, { wake[0], POLLIN, 0 } };
			const int n = ::poll(fds, 2, timeout);
			if (n < 0 && errno != EINTR) break;
			if (fds[1].revents) break; // stop()
			if (n > 0 && (fds[0].revents & POLLIN)) {
				const bool was_empty = pending.empty();
				const ssize_t got = ::read(fd, buffer.data(), buffer.size());
				for (ssize_t at = 0; got > 0 && at < got;) {
					const auto* e = reinterpret_cast<const inotify_event*>(buffer.data() + at);
					at += static_cast<ssize_t>(sizeof(inotify_event) + e->len);
					handle(*e);
				}
				if (was_empty && !pending.empty()) deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(coalesce_ms);
			}
			if (!pending.empty() && std::chrono::steady_clock::now() >= deadline) {
				callback(pending.take());
				deadline = std::chrono::steady_clock::time_point::max();
			}
		}
	}

	void handle(const inotify_event& e) {
		if (e.mask & IN_Q_OVERFLOW) {
			pending.add(root, Change::Type::Overflow);
			return;
		}
		auto it = folders.find(e.wd);
		if (it == folders.end()) return;
		if (e.mask & (IN_IGNORED | IN_DELETE_SELF | IN_MOVE_SELF)) {
			if (e.mask & IN_IGNORED) folders.erase(it);
			return;
		}
		const std::string name = e.len ? std::string(e.name) : std::string();
		if (name.empty()) return;
		const std::string path = it->second + "/" + name;
		const bool dir = (e.mask & IN_ISDIR) != 0;
		if (dir && skip && skip(name)) return;
		if (!recursive && it->second != root) return;
		if (e.mask & (IN_CREATE | IN_MOVED_TO)) {
			pending.add(path, Change::Type::Created);
			if (dir && recursive) add(path, true);
		} else if (e.mask & (IN_DELETE | IN_MOVED_FROM)) {
			pending.add(path, Change::Type::Deleted);
		} else if (!dir) {
			pending.add(path, Change::Type::Changed);
		}
	}

	~Impl() {
		if (wake[1] >= 0) {
			const char c = 1;
			(void)!::write(wake[1], &c, 1);
		}
		if (thread.joinable()) thread.join();
		if (fd >= 0) ::close(fd);
		for (int w : wake)
			if (w >= 0) ::close(w);
	}
};

bool TreeWatcher::start(const std::string& root, bool recursive, std::function<bool(std::string_view)> skip_dir, Callback callback, int coalesce_ms) {
	stop();
	auto impl = std::make_unique<Impl>();
	impl->root = root.size() > 1 && root.back() == '/' ? root.substr(0, root.size() - 1) : root;
	impl->recursive = recursive;
	impl->skip = std::move(skip_dir);
	impl->callback = std::move(callback);
	impl->coalesce_ms = coalesce_ms;
	impl->fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	if (impl->fd < 0 || ::pipe(impl->wake) != 0) return false;
	impl->add(impl->root, false);
	if (impl->folders.empty()) return false;
	Impl* raw = impl.get();
	impl->thread = std::thread([raw] { raw->run(); });
	impl_ = std::move(impl);
	return true;
}

#elif defined(__APPLE__)

struct TreeWatcher::Impl {
	FSEventStreamRef stream = nullptr;
	dispatch_queue_t queue = nullptr;
	std::string root, real_root;
	bool recursive = true;
	std::function<bool(std::string_view)> skip;
	Callback callback;

	static void on_events(ConstFSEventStreamRef, void* info, size_t count, void* paths, const FSEventStreamEventFlags flags[],
		const FSEventStreamEventId[]) {
		auto* self = static_cast<Impl*>(info);
		auto** list = static_cast<char**>(paths);
		Pending pending;
		for (size_t i = 0; i < count; ++i) {
			std::string path = list[i];
			// FSEvents names the real path (/private/tmp for /tmp): back to the one asked for
			if (!self->real_root.empty() && path.rfind(self->real_root, 0) == 0) path = self->root + path.substr(self->real_root.size());
			while (path.size() > 1 && path.back() == '/') path.pop_back();
			const FSEventStreamEventFlags f = flags[i];
			if (f & (kFSEventStreamEventFlagMustScanSubDirs | kFSEventStreamEventFlagUserDropped | kFSEventStreamEventFlagKernelDropped)) {
				pending.add(self->root, Change::Type::Overflow);
				continue;
			}
			if (path.rfind(self->root, 0) != 0 || path == self->root) continue;
			if (in_skipped(self->root, path, self->skip)) continue;
			const bool dir = (f & kFSEventStreamEventFlagItemIsDir) != 0;
			if (dir && self->skip && self->skip(files::name_of(path))) continue;
			if (!self->recursive && !direct_child(self->root, path)) continue;
			std::error_code error;
			const bool exists = fs::exists(fs::symlink_status(path, error));
			if (!exists) pending.add(path, Change::Type::Deleted);
			else if (f & (kFSEventStreamEventFlagItemCreated | kFSEventStreamEventFlagItemRenamed)) pending.add(path, Change::Type::Created);
			else if (!dir) pending.add(path, Change::Type::Changed);
		}
		if (!pending.empty()) self->callback(pending.take());
	}

	~Impl() {
		if (stream) {
			FSEventStreamStop(stream);
			FSEventStreamInvalidate(stream);
			FSEventStreamRelease(stream);
		}
		if (queue) {
			dispatch_sync_f(queue, nullptr, [](void*) {}); // a callback in progress ends first
			dispatch_release(queue);
		}
	}
};

bool TreeWatcher::start(const std::string& root, bool recursive, std::function<bool(std::string_view)> skip_dir, Callback callback, int coalesce_ms) {
	stop();
	auto impl = std::make_unique<Impl>();
	impl->root = root.size() > 1 && root.back() == '/' ? root.substr(0, root.size() - 1) : root;
	char real[PATH_MAX];
	if (::realpath(impl->root.c_str(), real) && impl->root != real) impl->real_root = real;
	impl->recursive = recursive;
	impl->skip = std::move(skip_dir);
	impl->callback = std::move(callback);
	std::error_code error;
	if (!fs::is_directory(impl->root, error)) return false;
	CFStringRef path = CFStringCreateWithCString(nullptr, impl->root.c_str(), kCFStringEncodingUTF8);
	const void* values[] = { path };
	CFArrayRef paths = CFArrayCreate(nullptr, values, 1, &kCFTypeArrayCallBacks);
	FSEventStreamContext context{ 0, impl.get(), nullptr, nullptr, nullptr };
	impl->stream = FSEventStreamCreate(nullptr, &Impl::on_events, &context, paths, kFSEventStreamEventIdSinceNow, coalesce_ms / 1000.0,
		kFSEventStreamCreateFlagFileEvents | kFSEventStreamCreateFlagNoDefer);
	CFRelease(paths);
	CFRelease(path);
	if (!impl->stream) return false;
	impl->queue = dispatch_queue_create("custom_editor.tree_watcher", DISPATCH_QUEUE_SERIAL);
	FSEventStreamSetDispatchQueue(impl->stream, impl->queue);
	if (!FSEventStreamStart(impl->stream)) return false;
	impl_ = std::move(impl);
	return true;
}

#elif defined(_WIN32)

struct TreeWatcher::Impl {
	HANDLE dir = INVALID_HANDLE_VALUE;
	HANDLE stop_event = nullptr, io_event = nullptr;
	std::thread thread;
	std::string root;
	bool recursive = true;
	std::function<bool(std::string_view)> skip;
	Callback callback;
	int coalesce_ms = 100;

	static std::string utf8(const wchar_t* text, int chars) {
		const int size = WideCharToMultiByte(CP_UTF8, 0, text, chars, nullptr, 0, nullptr, nullptr);
		std::string out(static_cast<size_t>(std::max(0, size)), '\0');
		if (size > 0) WideCharToMultiByte(CP_UTF8, 0, text, chars, out.data(), size, nullptr, nullptr);
		return out;
	}

	void run() {
		alignas(DWORD) static thread_local char buffer[64 * 1024];
		Pending pending;
		OVERLAPPED ov{};
		ov.hEvent = io_event;
		const DWORD filter = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE |
			FILE_NOTIFY_CHANGE_CREATION;
		bool armed = false;
		for (;;) {
			if (!armed) {
				ResetEvent(io_event);
				if (!ReadDirectoryChangesW(dir, buffer, sizeof(buffer), recursive ? TRUE : FALSE, filter, nullptr, &ov, nullptr)) break;
				armed = true;
			}
			HANDLE handles[2] = { stop_event, io_event };
			const DWORD wait = WaitForMultipleObjects(2, handles, FALSE, pending.empty() ? INFINITE : static_cast<DWORD>(coalesce_ms));
			if (wait == WAIT_OBJECT_0) break;
			if (wait == WAIT_TIMEOUT) {
				callback(pending.take());
				continue;
			}
			DWORD bytes = 0;
			armed = false;
			if (!GetOverlappedResult(dir, &ov, &bytes, FALSE)) break;
			if (bytes == 0) {
				pending.add(root, Change::Type::Overflow);
				continue;
			}
			for (const char* at = buffer;;) {
				const auto* info = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(at);
				std::string rel = utf8(info->FileName, static_cast<int>(info->FileNameLength / sizeof(wchar_t)));
				for (char& c : rel)
					if (c == '\\') c = '/';
				const std::string path = root + "/" + rel;
				if (!in_skipped(root, path, skip) && !(skip && skip(files::name_of(rel)))) {
					switch (info->Action) {
					case FILE_ACTION_ADDED:
					case FILE_ACTION_RENAMED_NEW_NAME: pending.add(path, Change::Type::Created); break;
					case FILE_ACTION_REMOVED:
					case FILE_ACTION_RENAMED_OLD_NAME: pending.add(path, Change::Type::Deleted); break;
					default: pending.add(path, Change::Type::Changed); break;
					}
				}
				if (info->NextEntryOffset == 0) break;
				at += info->NextEntryOffset;
			}
		}
		if (armed) CancelIo(dir);
	}

	~Impl() {
		if (stop_event) SetEvent(stop_event);
		if (thread.joinable()) thread.join();
		if (dir != INVALID_HANDLE_VALUE) CloseHandle(dir);
		if (stop_event) CloseHandle(stop_event);
		if (io_event) CloseHandle(io_event);
	}
};

bool TreeWatcher::start(const std::string& root, bool recursive, std::function<bool(std::string_view)> skip_dir, Callback callback, int coalesce_ms) {
	stop();
	auto impl = std::make_unique<Impl>();
	impl->root = root.size() > 1 && root.back() == '/' ? root.substr(0, root.size() - 1) : root;
	impl->recursive = recursive;
	impl->skip = std::move(skip_dir);
	impl->callback = std::move(callback);
	impl->coalesce_ms = coalesce_ms;
	impl->dir = CreateFileW(files::os_path(fs::path(impl->root)).wstring().c_str(), FILE_LIST_DIRECTORY,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
	if (impl->dir == INVALID_HANDLE_VALUE) return false;
	impl->stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	impl->io_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	Impl* raw = impl.get();
	impl->thread = std::thread([raw] { raw->run(); });
	impl_ = std::move(impl);
	return true;
}

#else

struct TreeWatcher::Impl {};

bool TreeWatcher::start(const std::string&, bool, std::function<bool(std::string_view)>, Callback, int) { return false; }

#endif

TreeWatcher::TreeWatcher() = default;
TreeWatcher::~TreeWatcher() { stop(); }
void TreeWatcher::stop() { impl_.reset(); }

} // namespace ed::remote
