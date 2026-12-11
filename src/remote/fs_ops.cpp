#include "remote/fs_ops.hpp"

#include "core/files.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <fstream>

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace ed::remote {

namespace fs = std::filesystem;

const char* change_type_name(Change::Type type) {
	switch (type) {
	case Change::Type::Created: return "created";
	case Change::Type::Deleted: return "deleted";
	case Change::Type::Overflow: return "overflow";
	case Change::Type::Changed: break;
	}
	return "changed";
}

Change::Type change_type_from(std::string_view name) {
	if (name == "created") return Change::Type::Created;
	if (name == "deleted") return Change::Type::Deleted;
	if (name == "overflow") return Change::Type::Overflow;
	return Change::Type::Changed;
}

namespace {

const char* type_name(FileStat::Type t) {
	switch (t) {
	case FileStat::Type::File: return "file";
	case FileStat::Type::Dir: return "dir";
	case FileStat::Type::Link: return "link";
	case FileStat::Type::Other: return "other";
	case FileStat::Type::None: break;
	}
	return "none";
}

FileStat::Type type_from(std::string_view s) {
	if (s == "file") return FileStat::Type::File;
	if (s == "dir") return FileStat::Type::Dir;
	if (s == "link") return FileStat::Type::Link;
	if (s == "other") return FileStat::Type::Other;
	return FileStat::Type::None;
}

// nanoseconds since 1970: file_clock's own epoch is 1970 in libc++ only (2174 in libstdc++, 1601 in
// MSVC). The offset between the clocks, whole seconds, is measured once (clock_cast / to_sys are not
// everywhere), so the same file time always gives the same number.
int64_t to_ns(fs::file_time_type t) {
	using namespace std::chrono;
	// in the clocks' own units first: nanoseconds since 1601 do not fit in 64 bits
	static const seconds offset = round<seconds>(system_clock::now().time_since_epoch() - fs::file_time_type::clock::now().time_since_epoch());
	return duration_cast<nanoseconds>(t.time_since_epoch() + offset).count();
}

fs::path os(std::string_view path) { return files::os_path(fs::path(std::string(path))); }

bool fail(Error& error, std::string code, std::string message) {
	error = { std::move(code), std::move(message) };
	return false;
}

} // namespace

Json stat_json(const FileStat& st) {
	return Json::object({ { "exists", st.exists }, { "type", type_name(st.type) }, { "link", st.is_link }, { "size", static_cast<double>(st.size) },
		{ "mtime_ns", std::to_string(st.mtime_ns) }, { "mode", static_cast<double>(st.mode) } });
}

FileStat stat_from(const Json& json) {
	FileStat st;
	st.exists = json["exists"].as_bool();
	st.type = type_from(json["type"].as_string());
	st.is_link = json["link"].as_bool();
	st.size = static_cast<uint64_t>(json["size"].as_number());
	st.mtime_ns = std::strtoll(json["mtime_ns"].as_string().c_str(), nullptr, 10);
	st.mode = static_cast<uint32_t>(json["mode"].as_number());
	return st;
}

namespace fsops {

std::string expand(std::string_view path) {
	if (path == "~") return files::generic(files::home());
	if (path.rfind("~/", 0) == 0) return files::generic(files::home()) + std::string(path.substr(1));
	return std::string(path);
}

Error error_of(const std::error_code& error, std::string_view path) {
	std::string code = "EIO";
	if (error == std::errc::no_such_file_or_directory) code = "ENOENT";
	else if (error == std::errc::file_exists) code = "EEXIST";
	else if (error == std::errc::permission_denied || error == std::errc::operation_not_permitted) code = "EACCES";
	else if (error == std::errc::not_a_directory) code = "ENOTDIR";
	else if (error == std::errc::is_a_directory) code = "EISDIR";
	else if (error == std::errc::directory_not_empty) code = "ENOTEMPTY";
	return { code, std::string(path) + ": " + error.message() };
}

FileStat stat(std::string_view path) {
	FileStat st;
	const fs::path p = os(path);
	std::error_code error;
	const fs::file_status link = fs::symlink_status(p, error);
	if (error || !fs::exists(link)) return st;
	st.exists = true;
	st.is_link = fs::is_symlink(link);
	const fs::file_status s = st.is_link ? fs::status(p, error) : link;
	if (error || !fs::exists(s)) {
		st.type = FileStat::Type::Link; // a dangling link
		return st;
	}
	st.type = fs::is_directory(s) ? FileStat::Type::Dir : fs::is_regular_file(s) ? FileStat::Type::File : FileStat::Type::Other;
	if (st.type == FileStat::Type::File) st.size = fs::file_size(p, error);
	st.mtime_ns = to_ns(fs::last_write_time(p, error));
	st.mode = static_cast<uint32_t>(s.permissions()) & 07777u;
	return st;
}

bool list(std::string_view path, std::vector<DirEntry>& out, Error& error) {
	out.clear();
	const fs::path p = os(path);
	std::error_code ec;
	if (!fs::is_directory(p, ec)) return fail(error, ec ? error_of(ec, path).code : fs::exists(p, ec) ? "ENOTDIR" : "ENOENT", std::string(path) + ": not a folder");
	for (fs::directory_iterator it(p, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
		DirEntry e;
		e.name = it->path().filename().string();
		std::error_code se;
		e.is_link = it->is_symlink(se);
		e.is_dir = it->is_directory(se);
		if (!e.is_dir && it->is_regular_file(se)) e.size = it->file_size(se);
		e.mtime_ns = to_ns(it->last_write_time(se));
		out.push_back(std::move(e));
	}
	if (ec) {
		error = error_of(ec, path);
		return false;
	}
	std::sort(out.begin(), out.end(), [](const DirEntry& a, const DirEntry& b) {
		if (a.is_dir != b.is_dir) return a.is_dir;
		return std::lexicographical_compare(a.name.begin(), a.name.end(), b.name.begin(), b.name.end(), [](char x, char y) {
			return std::tolower(static_cast<unsigned char>(x)) < std::tolower(static_cast<unsigned char>(y));
		});
	});
	return true;
}

bool read(std::string_view path, uint64_t offset, uint64_t length, std::string& out, FileStat& st, bool& eof, Error& error) {
	out.clear();
	eof = false;
	st = stat(path);
	if (!st.exists) return fail(error, "ENOENT", std::string(path) + ": no such file");
	if (st.is_dir()) return fail(error, "EISDIR", std::string(path) + ": is a folder");
	if (length == 0 || length > kFileChunk) length = kFileChunk;
	std::ifstream file(os(path), std::ios::binary);
	if (!file) return fail(error, "EACCES", std::string(path) + ": cannot be read");
	if (offset >= st.size) {
		eof = true;
		return true;
	}
	file.seekg(static_cast<std::streamoff>(offset));
	const uint64_t want = std::min<uint64_t>(length, st.size - offset);
	out.resize(static_cast<size_t>(want));
	file.read(out.data(), static_cast<std::streamsize>(want));
	out.resize(static_cast<size_t>(file.gcount()));
	eof = offset + out.size() >= st.size;
	return true;
}

namespace {

// where a write's chunks go: beside the file (same file system: the rename is atomic), hidden
fs::path temporary_of(const fs::path& target, std::string_view token) {
	std::string safe;
	for (char c : token) safe += std::isalnum(static_cast<unsigned char>(c)) ? c : '_';
	return target.parent_path() / ("." + target.filename().string() + ".ced-" + safe.substr(0, 40) + ".tmp");
}

bool append_file(const fs::path& path, std::string_view data, bool truncate, bool sync) {
#ifdef _WIN32
	std::ofstream file(path, std::ios::binary | (truncate ? std::ios::trunc : std::ios::app));
	if (!file) return false;
	file.write(data.data(), static_cast<std::streamsize>(data.size()));
	file.flush();
	(void)sync;
	return static_cast<bool>(file);
#else
	const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | (truncate ? O_TRUNC : O_APPEND), 0644);
	if (fd < 0) return false;
	size_t done = 0;
	while (done < data.size()) {
		const ssize_t n = ::write(fd, data.data() + done, data.size() - done);
		if (n < 0) {
			if (errno == EINTR) continue;
			::close(fd);
			return false;
		}
		done += static_cast<size_t>(n);
	}
	if (sync) ::fsync(fd);
	return ::close(fd) == 0;
#endif
}

} // namespace

bool write_chunk(std::string_view path, std::string_view token, uint64_t offset, std::string_view data, bool final,
	const std::optional<FileStat>& expect, bool create_parents, FileStat& result, Error& error) {
	fs::path target = os(path);
	std::error_code ec;
	// a link is written through: the file it points to changes, the link stays
	if (fs::is_symlink(fs::symlink_status(target, ec))) {
		const fs::path resolved = fs::canonical(target, ec);
		if (!ec) target = resolved;
	}
	const fs::path temp = temporary_of(target, token);
	if (offset == 0) {
		if (expect) {
			const FileStat now = stat(files::generic(target));
			if (!now.same_content_stamp(*expect)) {
				return fail(error, "CONFLICT",
					now.exists ? std::string(path) + " changed since it was read" : std::string(path) + " was deleted since it was read");
			}
		}
		if (fs::is_directory(target, ec)) return fail(error, "EISDIR", std::string(path) + ": is a folder");
		if (create_parents) fs::create_directories(target.parent_path(), ec);
		if (!fs::is_directory(target.parent_path(), ec)) return fail(error, "ENOENT", files::generic(target.parent_path()) + ": no such folder");
	} else {
		const auto have = fs::file_size(temp, ec);
		if (ec || have != offset) {
			fs::remove(temp, ec);
			return fail(error, "BADREQ", std::string(path) + ": chunk out of order");
		}
	}
	if (!append_file(temp, data, offset == 0, final)) {
		fs::remove(temp, ec);
		return fail(error, "EACCES", std::string(path) + ": cannot write " + files::generic(temp.parent_path()));
	}
	if (!final) return true;
	// the old file's permissions (an executable script stays executable)
	if (const fs::file_status old = fs::status(target, ec); !ec && fs::exists(old)) fs::permissions(temp, old.permissions(), ec);
	ec.clear();
	fs::rename(temp, target, ec);
	if (ec) {
		// some file systems refuse to replace: write in place
		std::string all;
		bool ok = files::read(temp, all);
		fs::remove(temp, ec);
		ok = ok && append_file(target, all, true, true);
		if (!ok) return fail(error, "EACCES", std::string(path) + ": cannot be replaced");
	}
	result = stat(files::generic(target));
	return true;
}

bool write_all(std::string_view path, std::string_view data, const std::optional<FileStat>& expect, FileStat& result, Error& error) {
	static std::atomic<unsigned> counter{ 0 };
	const std::string token = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(++counter);
	return write_chunk(path, token, 0, data, true, expect, false, result, error);
}

bool rename(std::string_view from, std::string_view to, bool overwrite, Error& error) {
	std::error_code ec;
	const fs::path a = os(from), b = os(to);
	if (!fs::exists(fs::symlink_status(a, ec))) return fail(error, "ENOENT", std::string(from) + ": no such file");
	if (!overwrite && fs::exists(fs::symlink_status(b, ec))) return fail(error, "EEXIST", std::string(to) + " already exists");
	fs::rename(a, b, ec);
	if (ec) {
		error = error_of(ec, from);
		return false;
	}
	return true;
}

bool remove(std::string_view path, bool recursive, Error& error) {
	std::error_code ec;
	const fs::path p = os(path);
	if (!fs::exists(fs::symlink_status(p, ec))) return fail(error, "ENOENT", std::string(path) + ": no such file");
	if (recursive) fs::remove_all(p, ec);
	else fs::remove(p, ec);
	if (ec) {
		error = error_of(ec, path);
		return false;
	}
	return true;
}

bool mkdir(std::string_view path, bool parents, Error& error) {
	std::error_code ec;
	const fs::path p = os(path);
	if (fs::exists(p, ec)) return fail(error, "EEXIST", std::string(path) + " already exists");
	if (parents) fs::create_directories(p, ec);
	else fs::create_directory(p, ec);
	if (ec) {
		error = error_of(ec, path);
		return false;
	}
	return true;
}

} // namespace fsops
} // namespace ed::remote
