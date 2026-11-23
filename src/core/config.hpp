// editor.toml, the subset the editor reads. Same layout as the Odin editor's
// file, so one editor.toml serves both. Layers: defaults < user file <
// workspace file (<folder>/editor.toml).
#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace ed {

namespace fs = std::filesystem;

enum class KeymapMode { Default, Vim, Emacs };

struct LspServerConfig {
	std::string id, name, command;
	std::vector<std::string> args, languages;
	bool enabled = true;
	int priority = 0;
};

struct Config {
	int tab_size = 4;
	bool use_spaces = false;
	bool line_numbers = true;
	bool word_wrap = false;
	float font_size = 14.0f;
	float zoom = 1.0f;
	KeymapMode keymap = KeymapMode::Default;
	std::string theme = "ObsidianGlass";
	std::string font_path;
	int max_file_size_kb = 16 * 1024;
	int max_index_entries = 300000; // files and folders the workspace index keeps
	// [claude] show_in_explorer: the explorer's "Claude" group (the projects sessions work in)
	bool claude_show_in_explorer = true;
	// [review] base_branches: what a branch / worktree is compared with in the Changes of a
	// session (the newest merge-base wins); "origin/release/*" takes the highest version
	std::vector<std::string> review_base_branches = { "origin/master", "origin/main", "origin/develop",
		"origin/projeto-financeiro-develop", "origin/release/*", "origin/HEAD" };
	std::vector<LspServerConfig> lsp_servers;

	void load_file(const fs::path& path); // lays the file over the current values
	static fs::path user_file();
	static void write_default(const Config& config); // never overwrites
};

} // namespace ed
