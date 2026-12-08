// The application log: <config>/logs/odin.log (odin-server.log for the remote server), one line per
// message with its time, level and thread, scrubbed (core/scrub: no home path, no token, no
// e-mail) before it is written. Size-capped: past `max_bytes` the file becomes odin.log.1 (then .2,
// ... up to `keep`). Without init() nothing is written to disk.
//
// Two rings live in memory for the crash report (core/crash) and Sentry: the last log lines and
// the breadcrumbs (commands run, panels opened, session engine events: names only, never a prompt,
// a file's text or a path outside "~"). The crash handler reads them without a lock or an
// allocation (dump_*).
//
// Cost: a line is formatted, scrubbed and written to an open FILE* under a mutex; the editor logs
// what goes wrong, not every frame.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace ed::log {

enum class Level { Debug, Info, Warn, Error, Fatal };

// `dir`: where the file goes ("" -> only the rings); `name`: the file's name without ".log"
void init(const std::filesystem::path& dir, std::string name, size_t max_bytes = 2u << 20, int keep = 3);
// flushed and closed (at exit; later lines only reach the rings)
void shutdown();
// the file written ("" before init / without one)
std::filesystem::path file();

void write(Level level, std::string_view message);
inline void debug(std::string_view m) { write(Level::Debug, m); }
inline void info(std::string_view m) { write(Level::Info, m); }
inline void warn(std::string_view m) { write(Level::Warn, m); }
inline void error(std::string_view m) { write(Level::Error, m); }
// logged, and printed on stderr as before ("odin-editor: <message>")
void error_stderr(std::string_view message);

// "command", "panel", "session"...: what was done, never what was typed
void breadcrumb(std::string_view category, std::string_view message);
// also told to (the Sentry glue: its own breadcrumbs); nullptr: none
using BreadcrumbHook = void (*)(const char* category, const char* message);
void set_breadcrumb_hook(BreadcrumbHook hook);

// copies of the rings, oldest first (the report bundle, Sentry)
std::vector<std::string> tail(size_t max_lines = 200);
std::vector<std::string> breadcrumbs();

// the crash handler's view of the rings: no lock, no allocation; `out` gets each line (no '\n')
using Sink = void (*)(const char* text, size_t size, void* context);
void dump_tail(Sink out, void* context, int max_lines);
void dump_breadcrumbs(Sink out, void* context);

// pure: a line as written ("2026-12-07 10:11:12.345 INFO  t1 message")
std::string format_line(Level level, int64_t unix_ms, unsigned thread, std::string_view message);
const char* level_name(Level level);
// odin.log -> odin.log.1, odin.log.1 -> .2 ... the last one (keep) dropped
void rotate(const std::filesystem::path& file, int keep);
// a small number for the calling thread (1 for the first one that logged: the main thread)
unsigned thread_number();

} // namespace ed::log
