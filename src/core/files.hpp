// File system helpers on std::filesystem (portable: Windows, macOS, Linux).
#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace ed {

namespace fs = std::filesystem;

namespace files {

// Entries of a folder: folders first, then by name (case-insensitive). Errors give an empty list.
std::vector<fs::directory_entry> list(const fs::path& folder);
bool read(const fs::path& path, std::string& out);
bool write(const fs::path& path, std::string_view data);
fs::path home();
fs::path executable_dir();
// this program's own file (symlinks resolved)
fs::path executable_path();
// the per-user configuration folder (~/.config/custom_editor, %APPDATA%\custom_editor)
fs::path config_dir();
// '/' separators on every platform
std::string generic(const fs::path& path);
// path relative to root ('/' separators), or the whole path when outside it
std::string relative_to(const fs::path& path, const fs::path& root);
std::string name_of(std::string_view path);
bool same_path(const fs::path& a, const fs::path& b);

} // namespace files
} // namespace ed
