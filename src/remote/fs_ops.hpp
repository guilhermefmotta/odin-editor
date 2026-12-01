// File system operations of a Host, run where the files are: by the remote server for a remote
// target, in the editor's process for the local one (LocalHost). Pure code (std::filesystem and
// POSIX / Win32): no Raven. Blocking: call them from worker threads.
#pragma once

#include "remote/protocol.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace ed::remote {

struct FileStat {
	enum class Type { None, File, Dir, Link, Other };
	bool exists = false;
	Type type = Type::None; // a symlink reports what it points to; is_link says it was one
	bool is_link = false;
	uint64_t size = 0;
	int64_t mtime_ns = 0;   // on the clock of the machine that has the file (compared, never shown)
	uint32_t mode = 0;      // POSIX permission bits (0 on Windows)
	bool is_dir() const { return type == Type::Dir; }
	// what a conditional write compares
	bool same_content_stamp(const FileStat& other) const { return exists == other.exists && size == other.size && mtime_ns == other.mtime_ns; }
};

struct DirEntry {
	std::string name;
	bool is_dir = false, is_link = false;
	uint64_t size = 0;
	int64_t mtime_ns = 0;
};

struct Change {
	enum class Type { Created, Changed, Deleted, Overflow };
	std::string path; // absolute ('/' separators); the watched root for Overflow
	Type type = Type::Changed;
};

const char* change_type_name(Change::Type type);
Change::Type change_type_from(std::string_view name);

Json stat_json(const FileStat& st);
FileStat stat_from(const Json& json);

namespace fsops {

// "~" and "~/..." are the home folder; everything else as given
std::string expand(std::string_view path);
// the code of an error_code (ENOENT, EACCES...) and a message naming the path
Error error_of(const std::error_code& error, std::string_view path);

FileStat stat(std::string_view path);
// folders first, then by name (case-insensitive)
bool list(std::string_view path, std::vector<DirEntry>& out, Error& error);
// at most `length` bytes from `offset` (length 0: kFileChunk); eof when the end was reached
bool read(std::string_view path, uint64_t offset, uint64_t length, std::string& out, FileStat& stat, bool& eof, Error& error);
// One chunk of an atomic write: chunks go to a temporary file beside `path` (named after the
// token), offset 0 starts it (and checks `expect`: CONFLICT when the file changed since), the
// final one flushes it to disk, keeps the old file's permissions and renames it over the file.
bool write_chunk(std::string_view path, std::string_view token, uint64_t offset, std::string_view data, bool final,
	const std::optional<FileStat>& expect, bool create_parents, FileStat& result, Error& error);
// the whole file in one call (a chunk that is both first and last)
bool write_all(std::string_view path, std::string_view data, const std::optional<FileStat>& expect, FileStat& result, Error& error);
bool rename(std::string_view from, std::string_view to, bool overwrite, Error& error);
bool remove(std::string_view path, bool recursive, Error& error);
bool mkdir(std::string_view path, bool parents, Error& error);

} // namespace fsops
} // namespace ed::remote
