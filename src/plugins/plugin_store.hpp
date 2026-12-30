// The installed plugins on disk (docs/plans/plugins.md, G1): <config>/plugins/<id>/ holds one version
// of each (its package unpacked), <config>/plugins/state.json what Odin knows of them:
//   { "<id>": { "enabled": true, "version": "1.2.0", "granted": ["fs:workspace"], "source": "file" } }
//
// Installing is two steps, so the user can be asked first (the permissions): stage() unpacks a
// package (a .odinplugin zip, a folder, the bytes of a download) into <config>/plugins/.staging/ and
// reads its manifest; commit() puts it in place atomically (unpacked as <id>.new, the old folder
// renamed aside, the new one renamed in, the old one deleted: an interrupted update leaves the old
// version or the new one, never half of each) and records it. discard() drops a staged package.
//
// No window, no editor: unit tested in tests/unit_plugins.cpp with a temporary folder.
#pragma once

#include "plugins/manifest.hpp"

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ed::plugins {

namespace fs = std::filesystem;

// what state.json keeps of one plugin
struct PluginState {
	bool enabled = true;
	std::string version;
	std::vector<std::string> granted; // the permissions the user approved
	std::string source;               // "file", "url", "index", "dev", "folder"
	std::string origin;               // the file / URL it came from ("" unknown)
};
using StateMap = std::map<std::string, PluginState>;

// state.json <-> the map (unknown keys and broken entries are skipped)
StateMap parse_state(std::string_view json);
std::string serialize_state(const StateMap& state);

// a package unpacked and read, waiting for commit()
struct Staged {
	Manifest manifest;
	fs::path dir;     // its root (the folder with odin-plugin.toml)
	fs::path staging; // the staging folder to delete afterwards
	std::vector<std::string> warnings;
};

// an installed plugin, as listed
struct Installed {
	Manifest manifest;
	PluginState state;
	fs::path dir;
	std::string error; // its manifest could not be read (it stays listed, disabled, so it can be removed)
};

// limits for an archive (a hostile package cannot fill the disk)
inline constexpr size_t kMaxPackageBytes = 64u << 20;
inline constexpr size_t kMaxUnpackedBytes = 256u << 20;
inline constexpr size_t kMaxEntries = 20000;

class Store {
public:
	explicit Store(fs::path root); // <config>/plugins (an interrupted update there is finished or undone)
	const fs::path& root() const { return root_; }
	fs::path dir_of(std::string_view id) const { return root_ / std::string(id); }
	fs::path state_file() const { return root_ / "state.json"; }

	// state.json read again
	void reload();
	const StateMap& state() const { return state_; }
	const PluginState* state_of(std::string_view id) const;

	// every plugin of state.json whose folder is there, sorted by name
	std::vector<Installed> list() const;
	std::optional<Installed> installed(std::string_view id) const;

	// a .odinplugin (zip) or a plugin folder; nullopt and `error` when it is not a valid package
	std::optional<Staged> stage_path(const fs::path& path, std::string& error);
	// the bytes of a .odinplugin (a download)
	std::optional<Staged> stage_bytes(std::string_view zip, std::string& error);
	// installs (or updates) the staged package: `granted` the permissions approved; the plugin is
	// enabled (an update keeps it disabled when it was). Drops the staging folder either way.
	bool commit(Staged staged, std::vector<std::string> granted, std::string source, std::string origin, std::string& error);
	void discard(const Staged& staged);

	bool set_enabled(std::string_view id, bool enabled);
	// its folder and its state.json entry removed
	bool uninstall(std::string_view id, std::string& error);

private:
	bool save();
	void recover(); // an install or update that was interrupted: finished, or the old version back
	fs::path new_staging();
	std::optional<Staged> read_staged(const fs::path& staging, std::string& error);
	fs::path root_;
	StateMap state_;
};

// unpacks a zip's files into `dir` (refusing paths that leave it, links, and archives over the limits)
bool unpack_zip(std::string_view zip, const fs::path& dir, std::string& error);
// a folder's regular files and folders copied into `to` (links and .git left out, size capped)
bool copy_folder(const fs::path& from, const fs::path& to, std::string& error);
// a folder's files as a zip (stored, no compression): `dir`'s own files at the archive's root.
// For the samples / tests and `odin-editor --plugin-pack` later.
std::string pack_zip(const fs::path& dir);

} // namespace ed::plugins
