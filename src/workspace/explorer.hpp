// The explorer page of the sidebar: stacked sections in a vertical splitter,
// each resizable and collapsible to its header row (ui/workspace.xml, sb.explorer):
//   FILE EXPLORER     the workspace's folders (lazy tree from the file index)
//   AI SESSIONS       what the Claude sessions of this workspace work in outside
//                     its folders: worktrees, other repositories, "Outside git"
//   OUTLINE / SYMBOLS the current file's symbols (filled by Outline)
// Both trees are FileTreeView with a source of their own. A collapsed section
// leaves the splitter and its header waits in the strip under it; collapsed
// state and sizes are kept per workspace (the session).
#pragma once

#include "app/module.hpp"
#include "core/raven.hpp"
#include "workspace/file_tree_view.hpp"

#include <Raven.h>

#include <array>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ed {

class Explorer : public Module {
public:
	explicit Explorer(EditorApp& app);
	~Explorer() override;
	void init() override;

	void rebuild(); // from the workspace index (it calls this when a scan ends)
	void reveal(std::string_view relative_path);
	// git badge letters: 'M' modified, 'A' added, 'U' untracked, 'D' deleted, 0 none
	void set_git_statuses(std::unordered_map<std::string, char> statuses);
	// the badge of a file (workspace-relative path), 0 when clean
	char git_status_of(const std::string& relative) const {
		const auto it = git_.find(relative);
		return it == git_.end() ? 0 : it->second;
	}
	// the AI SESSIONS section again (the projects the sessions work in changed)
	void refresh_claude();

	// Sections other modules add (external panels): `content` under a header row with
	// the title, a count and the chevron; placed above OUTLINE / SYMBOLS, collapsible and
	// resizable like the others. `toggle_command`: what the header click runs.
	void add_section(const std::string& id, const std::string& title, Rid content, const std::string& toggle_command);
	void remove_section(const std::string& id);
	void set_section_count(const std::string& id, const std::string& count);
	void set_section_collapsed(const std::string& id, bool collapsed);
	bool section_collapsed(const std::string& id) const;

	// collapsed flags and sizes of the sections, for the session file ("c0,h0;c1,h1;c2,h2")
	std::string sections_state() const;
	void apply_sections_state(std::string_view state);

private:
	class WorkspaceSource;
	class AiSource;
	enum Section { kFiles, kAi, kOutline, kSections };
	enum AiKind { kAiProject = 1, kAiOutside, kAiDir, kAiFile };
	struct SectionUi {
		const char* id;    // "files", "ai", "outline"
		const char* title; // "FILE EXPLORER"
		Rid pane = R_INVALID_ID, head = R_INVALID_ID, strip_head = R_INVALID_ID;
		bool collapsed = false;
		bool touched = false; // the user collapsed / opened it (AI SESSIONS opens by itself otherwise)
		std::string count;
		int scope = -1; // the Workspace::Scope its "Search" checkboxes switch, -1 none
		Rid search = R_INVALID_ID, strip_search = R_INVALID_ID;
	};

	void build_sections();
	void set_collapsed(Section section, bool collapsed, bool by_user);
	void update_headers();
	void set_searched(int scope, bool included);

	std::string target_folder() const; // where "new file" goes
	void new_entry(bool folder);
	bool is_root(const TreeRow& row) const;
	void rename_selected();
	void delete_selected();
	void open_context_menu(float x, float y);
	void open_ai_menu(const TreeRow& row, float x, float y);
	// the selected row of either tree, and its file on disk
	const TreeRow* selected() const;
	static void on_filter_changed(Rid input, const char* text, void* user_data);

	std::unique_ptr<WorkspaceSource> files_source_;
	std::unique_ptr<AiSource> ai_source_;
	std::unique_ptr<FileTreeView> files_, ai_;
	std::array<SectionUi, kSections> sections_{ {
		{ "files", "FILE EXPLORER", R_INVALID_ID, R_INVALID_ID, R_INVALID_ID, false, false, {}, 0 },
		{ "ai", "AI SESSIONS", R_INVALID_ID, R_INVALID_ID, R_INVALID_ID, false, false, {}, 1 },
		{ "outline", "OUTLINE / SYMBOLS" },
	} };
	struct ExtraSection {
		std::string id, title, count;
		Rid pane = R_INVALID_ID, strip_head = R_INVALID_ID, label = R_INVALID_ID, label2 = R_INVALID_ID;
		Rid count_label = R_INVALID_ID, count_label2 = R_INVALID_ID;
		bool collapsed = false;
	};
	std::vector<ExtraSection> extras_;
	ExtraSection* extra(const std::string& id);
	Rid splitter_ = R_INVALID_ID, strip_ = R_INVALID_ID;
	Rid filter_ = R_INVALID_ID, root_label_ = R_INVALID_ID, branch_label_ = R_INVALID_ID;
	Rid menu_ = R_INVALID_ID, ai_menu_ = R_INVALID_ID;
	int ai_target_ = -1; // the project the AI SESSIONS menu acts on
	const FileTreeView* last_focus_ = nullptr; // the tree a command acts on
	std::unordered_map<std::string, char> git_;
	std::string filter_text_;
	Timer filter_timer_;
};

} // namespace ed
