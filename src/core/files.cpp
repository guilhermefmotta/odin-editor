#include "core/files.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <iterator>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

namespace ed::files {

namespace {

bool less_ci(const std::string& a, const std::string& b) {
	const size_t n = std::min(a.size(), b.size());
	for (size_t i = 0; i < n; ++i) {
		const int x = std::tolower(static_cast<unsigned char>(a[i]));
		const int y = std::tolower(static_cast<unsigned char>(b[i]));
		if (x != y) return x < y;
	}
	if (a.size() != b.size()) return a.size() < b.size();
	return a < b;
}

} // namespace

std::vector<fs::directory_entry> list(const fs::path& folder) {
	std::vector<fs::directory_entry> entries;
	std::error_code error;
	for (fs::directory_iterator it(folder, fs::directory_options::skip_permission_denied, error), end; !error && it != end; it.increment(error)) {
		entries.push_back(*it);
	}
	std::sort(entries.begin(), entries.end(), [](const fs::directory_entry& a, const fs::directory_entry& b) {
		std::error_code e;
		const bool da = a.is_directory(e), db = b.is_directory(e);
		if (da != db) return da;
		return less_ci(a.path().filename().string(), b.path().filename().string());
	});
	return entries;
}

bool read(const fs::path& path, std::string& out) {
	std::ifstream file(path, std::ios::binary);
	if (!file) return false;
	file.seekg(0, std::ios::end);
	const auto size = file.tellg();
	if (size < 0) return false;
	out.resize(static_cast<size_t>(size));
	file.seekg(0, std::ios::beg);
	file.read(out.data(), size);
	return static_cast<bool>(file) || file.eof();
}

bool write(const fs::path& path, std::string_view data) {
	// write a sibling then rename: a crash never leaves half a file
	fs::path temporary = path;
	temporary += ".custom_editor.tmp";
	{
		std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
		if (!file) return false;
		file.write(data.data(), static_cast<std::streamsize>(data.size()));
		if (!file) return false;
	}
	std::error_code error;
	fs::rename(temporary, path, error);
	if (error) {
		// some file systems refuse to replace: fall back to writing in place
		fs::remove(temporary, error);
		std::ofstream file(path, std::ios::binary | std::ios::trunc);
		if (!file) return false;
		file.write(data.data(), static_cast<std::streamsize>(data.size()));
		return static_cast<bool>(file);
	}
	return true;
}

fs::path home() {
	if (const char* h = std::getenv("HOME"); h && *h) return h;
#ifdef _WIN32
	if (const char* h = std::getenv("USERPROFILE"); h && *h) return h;
#endif
	return fs::current_path();
}

fs::path executable_dir() { return executable_path().parent_path(); }

fs::path executable_path() {
#ifdef _WIN32
	wchar_t buffer[MAX_PATH * 4];
	const DWORD length = GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
	if (length == 0) return fs::current_path() / "custom_editor"; // its folder: the current one
	return fs::path(std::wstring(buffer, length));
#elif defined(__APPLE__)
	char buffer[4096];
	uint32_t size = sizeof(buffer);
	if (_NSGetExecutablePath(buffer, &size) != 0) return fs::current_path() / "custom_editor"; // its folder: the current one
	std::error_code error;
	const fs::path resolved = fs::weakly_canonical(buffer, error);
	return error ? fs::path(buffer) : resolved;
#else
	std::error_code error;
	const fs::path self = fs::read_symlink("/proc/self/exe", error);
	return error ? fs::current_path() / "custom_editor" : self;
#endif
}

fs::path config_dir() {
	fs::path base;
#ifdef _WIN32
	if (const char* a = std::getenv("APPDATA"); a && *a) base = a;
#endif
	if (base.empty()) {
		if (const char* x = std::getenv("XDG_CONFIG_HOME"); x && *x) base = x;
		else base = home() / ".config";
	}
	fs::path dir = base / "custom_editor";
	std::error_code error;
	fs::create_directories(dir, error);
	return dir;
}

std::string generic(const fs::path& path) { return path.generic_string(); }

std::string relative_to(const fs::path& path, const fs::path& root) {
	if (root.empty()) return generic(path);
	const std::string p = generic(path), r = generic(root);
	if (p.size() <= r.size() || p[r.size()] != '/') return p;
#if defined(_WIN32) || defined(__APPLE__)
	// case-insensitive file systems: "c:/Users/x" is below "C:/users" (Claude reports its cwd its own way)
	const bool below = std::equal(r.begin(), r.end(), p.begin(), [](char a, char b) {
		return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
	});
#else
	const bool below = p.compare(0, r.size(), r) == 0;
#endif
	return below ? p.substr(r.size() + 1) : p;
}

std::string name_of(std::string_view path) {
	const size_t slash = path.find_last_of("/\\");
	return std::string(slash == std::string_view::npos ? path : path.substr(slash + 1));
}

bool same_path(const fs::path& a, const fs::path& b) {
#if defined(_WIN32) || defined(__APPLE__)
	// case-insensitive file systems by default
	const std::string x = generic(a), y = generic(b);
	return x.size() == y.size() && std::equal(x.begin(), x.end(), y.begin(), [](char c, char d) {
		return std::tolower(static_cast<unsigned char>(c)) == std::tolower(static_cast<unsigned char>(d));
	});
#else
	return a == b;
#endif
}

} // namespace ed::files
