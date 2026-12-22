// The editor's themes: the bundled ones (ui/themes/*.xml, compiled in: the macOS-style originals and
// the VS Code themes converted by scripts/gen_themes.py) and the user's (<config>/themes/*.xml, each
// with a <name>.json sidecar: its title, publisher, license and source), installed from Settings ›
// Appearance (Browse VS Code Themes…, Import Theme File…). Settings lists them by title.
#pragma once

#include "core/theme_xml.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ed::themes {

namespace fs = std::filesystem;

struct Info {
	std::string name;    // Name= (editor.toml's theme)
	std::string title;   // "Tokyo Night Storm"
	fs::path file;
	bool dark = true;
	bool user = false;   // <config>/themes (removable)
	// where it came from (the sidecar of a user theme; the first comment of a bundled VS Code one)
	std::string author, license, source, extension, version, label;
};

// <config>/themes
fs::path user_dir();

// reads (and Rtheme_load-s) every bundled theme, then the user's: false when none could be loaded
bool load_all(const fs::path& ui_dir);
const std::vector<Info>& all();
// by name, or by title (case-insensitive)
const Info* find(std::string_view name_or_title);
// the title of a theme ("" for an unknown name: Raven's own looks)
std::string title_of(std::string_view name);

struct Origin {
	std::string author, license, source, extension, version, label;
};
// writes the theme (and its sidecar) into user_dir() and loads it; a name a bundled theme has gets
// the publisher appended. The name installed, or nullopt (error says why).
std::optional<std::string> install(theme_xml::Palette palette, const Origin& origin, std::string* error = nullptr);
// a user theme's files deleted (it stays usable until the editor restarts: themes cannot be unloaded)
bool remove(std::string_view name);

// pure: the parts of a theme file the list needs
std::string title_from_xml(std::string_view xml); // "<!-- Tokyo Night: ..." -> "Tokyo Night" ("" none)
std::string name_from_xml(std::string_view xml);  // Name="..."
bool dark_from_xml(std::string_view xml);         // Dark="true"

} // namespace ed::themes
