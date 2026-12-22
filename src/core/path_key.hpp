// One way to tell whether two paths are the same file / folder, and whether one is inside another,
// used wherever paths are compared as text (the workspaces' folders, the change ledgers, the search
// scope on absolute paths, git badges, roots):
//  - '\\' and '/' are the same separator; a trailing '/' does not count (but the root's: "/", "C:/");
//  - the "\\?\" (long path) and "\\?\UNC\" prefixes are dropped: "\\?\C:\x" is "C:/x",
//    "\\?\UNC\srv\share" is "//srv/share";
//  - a bare drive is its root: "C:" is "C:/"; the drive letter is upper case ("c:/x" is "C:/x");
//  - repeated separators are one ("a//b" is "a/b"), but a UNC path's leading "//";
//  - case is ignored for a Windows path (a drive or a UNC share) anywhere, and for every path on
//    Windows and macOS (their file systems ignore case by default); a POSIX path on Linux keeps it.
//
// Also a stable 64-bit hash (FNV-1a) for file names derived from a path or a key: std::hash differs
// between standard libraries (MSVC, MinGW's libstdc++, libc++) and versions, so a name made from it
// may not be found again by another build.
//
// Header-only, pure (no files): unit-tested in tests/unit_workspaces.cpp.
#pragma once

#include <cctype>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>

namespace ed::pathkey {

// a drive ("C:...") or a UNC share ("//server/...") after normal(): a Windows path
inline bool windows_style(std::string_view p) {
	return (p.size() >= 2 && std::isalpha(static_cast<unsigned char>(p[0])) && p[1] == ':') || p.starts_with("//") ||
		p.starts_with("\\\\");
}

// the two paths compare case-insensitively
inline bool fold_case(std::string_view a, std::string_view b) {
#if defined(_WIN32) || defined(__APPLE__)
	(void)a;
	(void)b;
	return true;
#else
	return windows_style(a) || windows_style(b);
#endif
}

// '/' separators, no long-path prefix, the drive letter upper case, "C:" as "C:/", repeated
// separators as one (a UNC's leading "//" stays; a URI's "scheme://" too), no trailing '/' (but the root's)
inline std::string normal(std::string_view path) {
	std::string p(path);
	for (char& c : p)
		if (c == '\\') c = '/';
	// "\\?\UNC\srv\share" -> "//srv/share"; "\\?\C:\x" -> "C:/x"; "\\.\C:\x" (device path) -> "C:/x"
	if (p.starts_with("//?/UNC/") || p.starts_with("//?/unc/")) p.erase(2, 6);
	else if ((p.starts_with("//?/") || p.starts_with("//./")) && p.size() >= 6 && std::isalpha(static_cast<unsigned char>(p[4])) && p[5] == ':')
		p.erase(0, 4);
	const bool drive = p.size() >= 2 && std::isalpha(static_cast<unsigned char>(p[0])) && p[1] == ':';
	if (drive) {
		p[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(p[0])));
		if (p.size() == 2) p += '/';
	}
	// repeated separators: after a UNC's "//", and never right after a URI scheme's ':' ("ssh://h")
	std::string out;
	out.reserve(p.size());
	for (size_t i = 0; i < p.size(); ++i) {
		const char c = p[i];
		if (c == '/' && !out.empty() && out.back() == '/' && i >= 2) {
			const size_t colon = out.size() >= 2 ? out.size() - 2 : std::string::npos;
			const bool after_scheme = colon != std::string::npos && out[colon] == ':' && !(drive && colon == 1);
			if (!after_scheme) continue;
		}
		out += c;
	}
	while (out.size() > 1 && out.back() == '/' && !(out.size() == 3 && out[1] == ':') && !(out.size() == 2 && out == "//") &&
		!(out.size() >= 3 && out[out.size() - 2] == '/' && out[out.size() - 3] == ':')) // "ssh://" stays
		out.pop_back();
	return out;
}

inline char folded(char c, bool fold) {
	return fold ? static_cast<char>(std::tolower(static_cast<unsigned char>(c))) : c;
}

// a path's comparison key: normal(), lower case when its case does not matter
inline std::string key(std::string_view path) {
	std::string k = normal(path);
	if (fold_case(k, k))
		for (char& c : k) c = folded(c, true);
	return k;
}

// Two paths ALREADY in normal() form, compared as the file system would (case as fold_case says),
// without allocating: < 0, 0, > 0 (a strict weak order: sorted vectors and maps of paths use it)
inline int compare_normal(std::string_view a, std::string_view b) {
	const bool fold = fold_case(a, b);
	const size_t n = a.size() < b.size() ? a.size() : b.size();
	for (size_t i = 0; i < n; ++i) {
		const auto x = static_cast<unsigned char>(folded(a[i], fold)), y = static_cast<unsigned char>(folded(b[i], fold));
		if (x != y) return x < y ? -1 : 1;
	}
	return a.size() == b.size() ? 0 : a.size() < b.size() ? -1 : 1;
}

// normal() paths ordered by compare_normal (transparent: finds by string_view)
struct Less {
	using is_transparent = void;
	bool operator()(std::string_view a, std::string_view b) const { return compare_normal(a, b) < 0; }
};

// the same file or folder
inline bool same(std::string_view a, std::string_view b) {
	if (a.empty() || b.empty()) return a.empty() && b.empty();
	return compare_normal(normal(a), normal(b)) == 0;
}

// `path` (normal()) is `root` (normal()) or inside it
inline bool under_normal(std::string_view root, std::string_view path) {
	if (root.empty() || path.empty()) return false;
	if (path.size() < root.size()) return false;
	if (compare_normal(path.substr(0, root.size()), root) != 0) return false;
	return path.size() == root.size() || root.back() == '/' || path[root.size()] == '/';
}

// `path` is `root` or inside it
inline bool under(std::string_view root, std::string_view path) {
	if (root.empty() || path.empty()) return false;
	return under_normal(normal(root), normal(path));
}

// 64-bit FNV-1a: the same on every compiler, library and platform
inline uint64_t fnv1a64(std::string_view text) {
	uint64_t h = 0xcbf29ce484222325ull;
	for (unsigned char c : text) {
		h ^= c;
		h *= 0x100000001b3ull;
	}
	return h;
}

// 16 hex digits of fnv1a64: a file name for a key
inline std::string stable_name(std::string_view text) { return std::format("{:016x}", fnv1a64(text)); }

} // namespace ed::pathkey
