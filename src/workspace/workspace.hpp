// The open folder, its file index and the recent files.
//
// The index is built on a worker thread and handed to the UI thread, so a
// large tree never blocks a frame. A generation number drops the result of a
// scan made for a folder that is no longer open.
#pragma once

#include "app/module.hpp"
#include "core/raven.hpp"
#include "workspace/workspace_roots.hpp"

#include <array>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace ed {

namespace fs = std::filesystem;

struct IndexEntry {
	std::string path; // as shown: relative to its root, "root-name/..." with several roots; '/' separators
	bool is_dir = false;
	int depth = 0;
	int root = 0; // index in Workspace::roots(); -1: a project of the explorer's "Claude" group
};

class Workspace : public Module {
public:
	static constexpr size_t kMaxEntries = 200000;
	static constexpr size_t kMaxRecents = 50;

	using Module::Module;
	void init() override;

	// a folder alone, or a .ced-workspace file: replaces the workspace (its tabs
	// are kept for later, the new one's reopen; every module follows)
	void open_folder(const fs::path& path);
	void open_workspace_file(const fs::path& file);
	// several roots in the same workspace
	void add_folder(const fs::path& path);
	void remove_folder(size_t index);
	bool save_workspace_as(const fs::path& file);
	// asks for a folder / a workspace file (system dialogs) and opens it
	void choose_folder();

	const WorkspaceRoots& roots() const { return roots_; }
	// the first root (a single-folder workspace: its folder)
	const fs::path& folder() const { return roots_.primary(); }
	bool has_folder() const { return !roots_.empty(); }
	// the root of the current file (else the first): where new terminals, Claude
	// sessions and git look first
	const fs::path& current_root() const;
	// the .ced-workspace file, empty for a plain folder (or roots not saved yet)
	const fs::path& file() const { return file_; }
	// "git-crab", "monorepo (3 folders)"
	std::string display_name() const;
	// identifies the workspace (tabs, sessions): its file, else its first folder
	fs::path key() const { return file_.empty() ? folder() : file_; }

	// the shown path of a file (see WorkspaceRoots), and back
	std::string relative(const fs::path& path) const { return roots_.relative(path); }
	fs::path absolute(std::string_view relative_path) const { return roots_.absolute(relative_path); }

	// The repositories / worktrees Claude sessions work in outside the roots (the
	// explorer's AI SESSIONS). Indexed too; their entries have absolute paths and root -1.
	void set_claude_roots(std::vector<fs::path> roots);
	const std::vector<fs::path>& claude_roots() const { return claude_roots_; }

	// What quick open, search in files, references and go to definition look in
	// (files()): one switch per scope, the explorer's "Search" checkboxes.
	// The workspace's folders are in by default, Claude's projects out.
	enum class Scope { Folders, Claude, Count };
	void set_searched(Scope scope, bool included);
	bool searched(Scope scope) const { return searched_[static_cast<size_t>(scope)]; }
	bool searches_anything() const;
	// for search UIs when nothing is included
	static constexpr const char* kNothingSearched = "No folders included in search: check \"Search\" in the Explorer";

	// after the workspace changed (another project, or a root added / removed);
	// switched: another project (the tabs were replaced)
	void on_changed(std::function<void(bool switched)> listener) { changed_listeners_.push_back(std::move(listener)); }

	// rescans in the background; listeners run on the UI thread when it is ready
	void reindex();
	bool indexing() const { return indexing_; }
	// folders and files, depth-first, folders before files; skipped folders not descended
	const std::vector<IndexEntry>& entries() const { return entries_; }
	// the files searched (quick open, search in files): the scopes checked in the explorer
	const std::vector<const IndexEntry*>& files() const { return files_; }
	void on_indexed(std::function<void()> listener) { listeners_.push_back(std::move(listener)); }

	// folders never descended (.git, node_modules, build...)
	static bool skipped_dir(std::string_view name);

	void touch_recent(const fs::path& path);
	const std::vector<std::string>& recents() const { return recents_; }

	// the system's folder / file dialog (async on macOS); done runs on the UI thread with the choice
	enum class Ask { Folder, OpenFile, SaveFile };
	void ask_path(Ask kind, const std::string& prompt, std::function<void(fs::path)> done);
private:
	void set_roots(WorkspaceRoots roots, fs::path file, bool switching);
	void load_recents();
	void save_recents() const;
	void switch_to_recent();

	WorkspaceRoots roots_;
	fs::path file_;
	std::vector<fs::path> claude_roots_;
	std::array<bool, static_cast<size_t>(Scope::Count)> searched_{ true, false };
	void rebuild_files(); // files() from entries() and the scopes searched
	std::vector<std::function<void(bool)>> changed_listeners_;
	std::vector<IndexEntry> entries_;
	std::vector<const IndexEntry*> files_;
	std::vector<std::function<void()>> listeners_;
	std::vector<std::string> recents_;
	int generation_ = 0;
	Rid menu_ = R_INVALID_ID;
	bool indexing_ = false;
};

} // namespace ed
