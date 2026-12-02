// The explorer page of the sidebar: stacked sections in a vertical splitter,
// each resizable and collapsible to its header row (ui/workspace.xml, sb.explorer):
//   FILE EXPLORER     the workspace's folders (lazy tree from the file index)
//   PLACES            the repository checkouts and worktrees the Claude sessions
//                     work in (one row each, named by branch); a click shows it in Changes
//   AI SESSIONS       the Claude sessions of this workspace (a click opens the session)
//   OUTLINE / SYMBOLS the current file's symbols (filled by Outline) A collapsed section
// leaves the splitter and its header waits in the strip under it; collapsed
// state and sizes are kept per workspace (the session).
#pragma once

#include "app/module.hpp"
#include "core/raven.hpp"
#include "workspace/file_tree_view.hpp"

#include <Raven.h>

#include <array>
#include <deque>
#include <map>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ed {

class Explorer : public Module {
public:
	// after a frame: the PLACES rows are fitted again when their width changed (labels never cut the base)
	void refit();
	explicit Explorer(EditorApp& app);
	~Explorer() override;
	void init() override;

	void rebuild(); // from the workspace index (it calls this when a scan ends)
	void reveal(std::string_view relative_path);
	// the open file and its folders drawn in the accent
	void mark_active();
	// git badge letters: 'M' modified, 'A' added, 'U' untracked, 'D' deleted, 0 none
	void set_git_statuses(std::unordered_map<std::string, char> statuses);
	// the badge of a file (workspace-relative path), 0 when clean
	char git_status_of(const std::string& relative) const {
		const auto it = git_.find(relative);
		return it == git_.end() ? 0 : it->second;
	}
	// PLACES and AI SESSIONS again (what the sessions work in, their state, changed)
	void refresh_claude();
	// AI SESSIONS only (a session's activity changed: working, its agents)
	void refresh_session_rows() { refresh_sessions(); }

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
	enum Section { kFiles, kPlaces, kAi, kOutline, kSections };
	static constexpr size_t kAllPlaces = static_cast<size_t>(-1); // PLACES' "(all)" row
	struct SectionUi {
		const char* id;    // "files", "ai", "outline"
		const char* title; // "FILE EXPLORER"
		Rid pane = R_INVALID_ID, head = R_INVALID_ID, strip_head = R_INVALID_ID;
		bool collapsed = false;
		bool touched = false; // the user collapsed / opened it (AI SESSIONS opens by itself otherwise)
		std::string count;
		int scope = -1; // the Workspace::Scope its "Search" checkboxes switch, -1 none
		Rid search = R_INVALID_ID, strip_search = R_INVALID_ID;
		bool session_default = false; // FILE EXPLORER closed by itself in a session's workspace
	};

	void build_sections();
	void set_collapsed(Section section, bool collapsed, bool by_user);
	void update_headers();
	void open_pane_fairly(Rid pane);
	void balance_panes();
	bool balance_pending_ = false;
	void set_searched(int scope, bool included);

	std::string target_folder() const; // where "new file" goes
	void new_entry(bool folder);
	void remote_new_entry(const std::filesystem::path& path, const std::string& relative, bool folder);
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true); // async remote answers check it
	bool is_root(const TreeRow& row) const;
	void rename_selected();
	void delete_selected();
	void open_context_menu(float x, float y);
	void open_place_menu(size_t index, float x, float y);
	void refresh_places();
	void refresh_sessions();
	static void on_place_clicked(Rid button, void* user_data);
	static int on_place_event(Rid row, const REvent* event, void* user_data);
	static void on_session_clicked(Rid button, void* user_data);
	// AI SESSIONS: double-click / F2 renames a session in place, a right click opens its menu
	static int on_session_event(Rid row, const REvent* event, void* user_data);
	std::map<std::string, Rid> session_rows_; // by session key
	static void on_touched_file_clicked(Rid button, void* user_data);
	// the selected row of either tree, and its file on disk
	const TreeRow* selected() const;
	static void on_filter_changed(Rid input, const char* text, void* user_data);

	std::unique_ptr<WorkspaceSource> files_source_;
	std::unique_ptr<FileTreeView> files_;
	// PLACES / AI SESSIONS rows: what a click acts on
	struct RowBinding {
		Explorer* self;
		size_t index;    // the place (working_projects) / the session row
		std::string key; // the session's key
	};
	std::deque<RowBinding> place_bindings_, session_bindings_;
	std::vector<Rid> busy_dots_; // AI SESSIONS: the dots of the sessions at work
	Timer pulse_;
	bool pulse_on_ = false;
	Rid places_list_ = R_INVALID_ID, sessions_list_ = R_INVALID_ID;
	size_t places_count_ = 0, sessions_count_ = 0, touched_count_ = 0;
	std::deque<RowBinding> file_bindings_; // TOUCHED file rows: the place, the file's path
	float places_width_ = 0.0f; // the width the PLACES labels were fitted to
	// the sidebar's width at the last rebuild: refit() rebuilds only when the sidebar is resized
	float places_outer_width_ = 0.0f;
	float sessions_width_ = 0.0f;       // the AI SESSIONS list's width its lines were fitted to
	float sessions_outer_width_ = 0.0f; // the sidebar's width then (what refit() follows)
	std::array<SectionUi, kSections> sections_{ {
		{ "files", "FILE EXPLORER", R_INVALID_ID, R_INVALID_ID, R_INVALID_ID, false, false, {}, 0 },
		{ "places", "PLACES", R_INVALID_ID, R_INVALID_ID, R_INVALID_ID, false, false, {}, 1 },
		{ "ai", "AI SESSIONS" },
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
	int ai_target_ = -1; // the place the PLACES menu acts on
	const FileTreeView* last_focus_ = nullptr; // the tree a command acts on
	std::unordered_map<std::string, char> git_;
	// the folders holding a changed file (colored, no letter): every repository of ~/dev at once
	// would make a scan of git_ per folder row too slow
	std::unordered_set<std::string> git_dirs_;
	std::string filter_text_;
	Timer filter_timer_;
};

} // namespace ed
