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
bool remote_uri(const fs::path& path) {
	const std::string p = path.generic_string();
	if (p.size() < 5 || p[4] != '/') return false;
	if (p[3] != ':') return false;
	std::string scheme = p.substr(0, 3);
	for (char& c : scheme) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	return scheme == "ssh" || scheme == "wsl" || scheme == "ctr"; // remote targets (docs/remote.md)
}
} // namespace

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

namespace {
RemoteFileRouting& file_routing() {
	static auto* r = new RemoteFileRouting;
	return *r;
}
} // namespace

// set once at startup, before the threads that read files
void set_remote_routing(RemoteFileRouting routing) { file_routing() = std::move(routing); }

bool is_remote(const fs::path& path) { return remote_uri(path); }

bool remote_entries(const fs::path& folder, std::vector<RemoteEntry>& out) {
	return remote_uri(folder) && file_routing().entries && file_routing().entries(folder, out);
}

bool remote_read_range(const fs::path& path, uint64_t offset, size_t length, std::string& out) {
	return remote_uri(path) && file_routing().read_range && file_routing().read_range(path, offset, length, out);
}

std::string remote_base(std::string_view path) {
	if (!remote_uri(fs::path(std::string(path)))) return {};
	std::string p(path);
	std::replace(p.begin(), p.end(), '\\', '/');
	size_t authority = 4; // after "ssh:" / "wsl:" / "ctr:"
	while (authority < p.size() && p[authority] == '/') ++authority;
	const size_t slash = p.find('/', authority);
	return p.substr(0, 4) + "//" + p.substr(authority, slash == std::string::npos ? std::string::npos : slash - authority);
}

std::string remote_canonical(std::string_view path) {
	const std::string base = remote_base(path);
	if (base.empty()) return std::string(path);
	std::string p(path);
	std::replace(p.begin(), p.end(), '\\', '/');
	size_t authority = 4;
	while (authority < p.size() && p[authority] == '/') ++authority;
	const size_t slash = p.find('/', authority);
	std::vector<std::string> parts;
	if (slash != std::string::npos) {
		size_t start = slash;
		while (start < p.size()) {
			size_t end = p.find('/', start + 1);
			if (end == std::string::npos) end = p.size();
			const std::string part = p.substr(start + 1, end - start - 1);
			if (part == "..") {
				if (!parts.empty()) parts.pop_back();
			} else if (!part.empty() && part != ".") {
				parts.push_back(part);
			}
			start = end;
		}
	}
	std::string out = base;
	for (const std::string& part : parts) out += "/" + part;
	return parts.empty() ? out + "/" : out;
}

std::vector<std::string> names(const fs::path& folder) {
	if (remote_uri(folder)) return file_routing().names ? file_routing().names(folder) : std::vector<std::string>();
	std::vector<std::string> out;
	for (const fs::directory_entry& e : list(folder)) {
		std::error_code error;
		out.push_back(e.path().filename().string() + (e.is_directory(error) ? "/" : ""));
	}
	return out;
}

bool read(const fs::path& path, std::string& out) {
	// ssh://, wsl://: through its Host (docs/remote.md), never a local file
	if (remote_uri(path)) return file_routing().read && file_routing().read(path, out);
	std::ifstream file(os_path(path), std::ios::binary);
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
	if (remote_uri(path)) return file_routing().write && file_routing().write(path, data); // never "./ssh:/host/..." on this disk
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
#ifdef _WIN32
	// Git Bash sets HOME as "/c/Users/me"
	if (const char* h = std::getenv("HOME"); h && *h) return fs::path(windows_path(h));
#else
	if (const char* h = std::getenv("HOME"); h && *h) return h;
#endif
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

std::string generic(const fs::path& path) {
	std::string g = path.generic_string();
	// a remote path that lexically_normal() made "ssh:/host/x": written "ssh://host/x" (one key)
	if (g.size() > 5 && g[4] == '/' && g[5] != '/' && remote_uri(path)) g.insert(4, "/");
	return g;
}

std::string windows_path(std::string_view path) {
	std::string p(path);
	std::replace(p.begin(), p.end(), '\\', '/');
	// "\\?\C:\x" and "\\?\UNC\server\share" (now "//?/...")
	if (p.starts_with("//?/UNC/")) p = "//" + p.substr(8);
	else if (p.starts_with("//?/") || p.starts_with("//./")) p = p.substr(4);
	auto drive = [](char c) { return std::isalpha(static_cast<unsigned char>(c)) != 0; };
	// "/c/x" (Git Bash, MSYS), "/mnt/c/x" (WSL), "/cygdrive/c/x"
	for (const std::string_view prefix : { std::string_view("/mnt/"), std::string_view("/cygdrive/"), std::string_view("/") }) {
		if (!p.starts_with(prefix) || p.size() < prefix.size() + 1) continue;
		const char letter = p[prefix.size()];
		const bool ends = p.size() == prefix.size() + 1 || p[prefix.size() + 1] == '/';
		if (!drive(letter) || !ends) continue;
		p = std::string(1, static_cast<char>(std::toupper(static_cast<unsigned char>(letter)))) + ":" +
			(p.size() > prefix.size() + 1 ? p.substr(prefix.size() + 1) : std::string("/"));
		return p;
	}
	if (p.size() >= 2 && drive(p[0]) && p[1] == ':') p[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(p[0])));
	return p;
}

fs::path os_path(const fs::path& path) {
#ifdef _WIN32
	const std::wstring w = path.wstring();
	if (w.size() < 240 || w.starts_with(L"\\\\?\\") || !path.is_absolute()) return path;
	std::wstring out = path.lexically_normal().make_preferred().wstring();
	if (out.starts_with(L"\\\\")) return fs::path(L"\\\\?\\UNC\\" + out.substr(2));
	return fs::path(L"\\\\?\\" + out);
#else
	return path;
#endif
}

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
	// remote paths: one spelling ("ssh:/h/x" is "ssh://h/x"), compared as they are (POSIX)
	if (remote_uri(a) || remote_uri(b)) return remote_canonical(generic(a)) == remote_canonical(generic(b));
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
