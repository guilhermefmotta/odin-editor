#include "core/log.hpp"

#include "core/scrub.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <format>
#include <mutex>

namespace fs = std::filesystem;

namespace ed::log {

namespace {

// a fixed ring of lines: written under its mutex, read by the crash handler without one
template <size_t Lines, size_t Width>
struct Ring {
	char text[Lines][Width] = {};
	std::atomic<uint64_t> count{ 0 };
	std::mutex mutex;

	void push(std::string_view line) {
		std::lock_guard lock(mutex);
		const uint64_t n = count.load(std::memory_order_relaxed);
		char* slot = text[n % Lines];
		const size_t size = std::min(line.size(), Width - 1);
		std::memcpy(slot, line.data(), size);
		slot[size] = '\0';
		count.store(n + 1, std::memory_order_release);
	}
	void dump(Sink out, void* context, int max_lines) const {
		const uint64_t n = count.load(std::memory_order_acquire);
		const uint64_t shown = std::min<uint64_t>({ n, Lines, static_cast<uint64_t>(max_lines < 0 ? 0 : max_lines) });
		for (uint64_t i = n - shown; i < n; ++i) {
			const char* line = text[i % Lines];
			out(line, ::strnlen(line, Width), context);
		}
	}
	std::vector<std::string> copy(size_t max_lines) {
		std::lock_guard lock(mutex);
		std::vector<std::string> lines;
		dump(
			[](const char* t, size_t s, void* c) { static_cast<std::vector<std::string>*>(c)->emplace_back(t, s); }, &lines,
			static_cast<int>(max_lines));
		return lines;
	}
};

Ring<256, 256>& lines() {
	static Ring<256, 256> r;
	return r;
}
Ring<100, 200>& crumbs() {
	static Ring<100, 200> r;
	return r;
}

struct File {
	std::mutex mutex;
	fs::path path;
	std::FILE* handle = nullptr;
	size_t size = 0, max_bytes = 2u << 20;
	int keep = 3;
};
File& the_file() {
	static File f;
	return f;
}

std::atomic<BreadcrumbHook> g_hook{ nullptr };

Level threshold() {
	static const Level level = [] {
		const char* v = std::getenv("ODIN_LOG_LEVEL");
		const std::string_view s = v ? v : "";
		if (s == "debug") return Level::Debug;
		if (s == "warn") return Level::Warn;
		if (s == "error") return Level::Error;
		return Level::Info;
	}();
	return level;
}

int64_t now_ms() {
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

std::tm local_time(std::time_t t) {
	std::tm tm{};
#ifdef _WIN32
	localtime_s(&tm, &t);
#else
	localtime_r(&t, &tm);
#endif
	return tm;
}

std::FILE* open_append(const fs::path& path) {
#ifdef _WIN32
	return _wfopen(path.wstring().c_str(), L"ab");
#else
	return std::fopen(path.c_str(), "ab");
#endif
}

} // namespace

const char* level_name(Level level) {
	switch (level) {
	case Level::Debug: return "DEBUG";
	case Level::Info: return "INFO";
	case Level::Warn: return "WARN";
	case Level::Error: return "ERROR";
	case Level::Fatal: return "FATAL";
	}
	return "?";
}

unsigned thread_number() {
	static std::atomic<unsigned> next{ 1 };
	thread_local const unsigned mine = next.fetch_add(1);
	return mine;
}

std::string format_line(Level level, int64_t unix_ms, unsigned thread, std::string_view message) {
	const std::tm t = local_time(static_cast<std::time_t>(unix_ms / 1000));
	std::string line = std::format("{:04}-{:02}-{:02} {:02}:{:02}:{:02}.{:03} {:<5} t{} ", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday,
		t.tm_hour, t.tm_min, t.tm_sec, static_cast<int>(unix_ms % 1000), level_name(level), thread);
	// one line per message
	for (char c : message) line += (c == '\n' || c == '\r') ? ' ' : c;
	while (!line.empty() && line.back() == ' ') line.pop_back();
	return line;
}

void rotate(const fs::path& file, int keep) {
	std::error_code error;
	if (keep < 1) {
		fs::remove(file, error);
		return;
	}
	fs::remove(fs::path(file.string() + "." + std::to_string(keep)), error);
	for (int i = keep - 1; i >= 1; --i) {
		const fs::path from(file.string() + "." + std::to_string(i));
		if (fs::exists(from, error)) fs::rename(from, fs::path(file.string() + "." + std::to_string(i + 1)), error);
	}
	if (fs::exists(file, error)) fs::rename(file, fs::path(file.string() + ".1"), error);
}

void init(const fs::path& dir, std::string name, size_t max_bytes, int keep) {
	(void)thread_number(); // the caller (main) is t1
	File& f = the_file();
	std::lock_guard lock(f.mutex);
	if (f.handle) std::fclose(f.handle);
	f.handle = nullptr;
	f.path.clear();
	f.max_bytes = max_bytes;
	f.keep = keep;
	if (dir.empty()) return;
	std::error_code error;
	fs::create_directories(dir, error);
	f.path = dir / (name + ".log");
	const auto size = fs::file_size(f.path, error);
	f.size = error ? 0 : static_cast<size_t>(size);
	if (f.size >= max_bytes) {
		rotate(f.path, keep);
		f.size = 0;
	}
	f.handle = open_append(f.path);
}

void shutdown() {
	File& f = the_file();
	std::lock_guard lock(f.mutex);
	if (f.handle) std::fclose(f.handle);
	f.handle = nullptr;
}

fs::path file() {
	File& f = the_file();
	std::lock_guard lock(f.mutex);
	return f.path;
}

void write(Level level, std::string_view message) {
	if (level < threshold()) return;
	std::string line = format_line(level, now_ms(), thread_number(), scrub::all(message));
	lines().push(line);
	File& f = the_file();
	std::lock_guard lock(f.mutex);
	if (!f.handle) return;
	line += '\n';
	if (f.size + line.size() > f.max_bytes) {
		std::fclose(f.handle);
		rotate(f.path, f.keep);
		f.handle = open_append(f.path);
		f.size = 0;
		if (!f.handle) return;
	}
	std::fwrite(line.data(), 1, line.size(), f.handle);
	std::fflush(f.handle); // a crash right after must not lose it
	f.size += line.size();
}

void error_stderr(std::string_view message) {
	std::fprintf(stderr, "odin-editor: %.*s\n", static_cast<int>(message.size()), message.data());
	write(Level::Error, message);
}

void breadcrumb(std::string_view category, std::string_view message) {
	const std::string clean = scrub::all(message);
	const std::tm t = local_time(static_cast<std::time_t>(now_ms() / 1000));
	crumbs().push(std::format("{:02}:{:02}:{:02} {}: {}", t.tm_hour, t.tm_min, t.tm_sec, category, clean));
	if (BreadcrumbHook hook = g_hook.load()) hook(std::string(category).c_str(), clean.c_str());
}

void set_breadcrumb_hook(BreadcrumbHook hook) { g_hook.store(hook); }

std::vector<std::string> tail(size_t max_lines) { return lines().copy(max_lines); }
std::vector<std::string> breadcrumbs() { return crumbs().copy(100); }

void dump_tail(Sink out, void* context, int max_lines) { lines().dump(out, context, max_lines); }
void dump_breadcrumbs(Sink out, void* context) { crumbs().dump(out, context, 100); }

} // namespace ed::log
