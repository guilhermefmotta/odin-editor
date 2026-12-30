// The floating quick open / command palette (layouts: editor_workspace_ctrl_p_quick_open_overlay,
// editor_workspace_command_palette). Prefixes: "" files (fuzzy, recent first), ">" commands,
// (matching and ranking: core/fuzzy, fzf's algorithm and search syntax)
// ":" line number, "@" symbols of the file.
//
// File matching runs on a worker thread over a snapshot of the workspace index; a
// generation number drops results of a query that was typed over. Rows are a fixed
// pool of widgets made once and refilled, so typing never builds widgets.
#pragma once

#include "app/module.hpp"
#include "core/draggable.hpp"

#include <Raven.h>

#include <array>
#include <functional>
#include <atomic>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace ed {

class Palette : public Module {
public:
	static constexpr int kMaxRows = 50;

	using Module::Module;
	void init() override;

	void open(std::string_view prefix);
	void close();
	bool is_open() const;

private:
	enum class Mode { Files, Commands, Line, Symbols };

	struct Row {
		Rid box = R_INVALID_ID, icon = R_INVALID_ID, kind = R_INVALID_ID, name = R_INVALID_ID, badge_box = R_INVALID_ID, badge = R_INVALID_ID;
		Rid lang_box = R_INVALID_ID, lang = R_INVALID_ID, path = R_INVALID_ID, meta = R_INVALID_ID, active = R_INVALID_ID;
	};

	// one result, whatever the mode
	struct Item {
		std::string name;             // shown in bold where matched
		std::vector<int> matched;     // byte offsets in name
		std::string detail;           // the line under the name
		std::string meta;             // right side: size + time, keys, "Ln 42"
		std::string lang;             // chip: ODIN, GLSL...
		std::string icon;             // icon name in ui/icons
		std::string target;           // file path (relative), command id, or empty
		int line = -1;                // symbols / line mode: 0-based line
		bool active = false;          // the file in front
		std::string command;          // a command among the files (an action on the selection, a match)
	};

	struct FileSnapshot; // the index copied for the worker thread

	bool build();
	void update();
	void update_files(const std::string& query);
	void update_commands(const std::string& query);
	// rows of the file search that are commands: what the agent can do with the selection (first), the
	// commands that match what is typed (last)
	std::vector<Item> selection_actions(const std::string& query) const;
	std::vector<Item> command_matches(const std::string& query, size_t most) const;
	std::string selection_; // "main.cpp, lines 10–24": what was selected when it opened ("" nothing)
	void update_line(const std::string& query);
	void update_symbols(const std::string& query);
	void show_items();
	void fill_row(const Row& row, const Item& item, bool selected);
	void select(int index);
	void accept(bool keep_open);
	void place();
	std::string query_text() const;
	Mode mode_of(const std::string& text) const;
	static Mode mode_of_prefix(char c);
	void show_mode();
	Mode mode_ = Mode::Files; // shown as a chip beside the query, not typed into it
	bool setting_text_ = false;
	Rid mode_box_ = R_INVALID_ID, mode_label_ = R_INVALID_ID;
	Rid scope_box_ = R_INVALID_ID, scope_label_ = R_INVALID_ID; // the search scope's chip (files mode)
	void show_scope();

	static void on_changed(Rid input, const char* text, void* user_data);
	static int on_input_event(Rid input, const REvent* event, void* user_data);
	static int on_row_event(Rid row, const REvent* event, void* user_data);
	static void on_closed(Rid content, int result, void* user_data);

	std::unique_ptr<Draggable> drag_; // by the header rows
	Rid root_ = R_INVALID_ID, input_ = R_INVALID_ID, count_ = R_INVALID_ID, hint_ = R_INVALID_ID;
	Rid list_ = R_INVALID_ID, rows_box_ = R_INVALID_ID, empty_ = R_INVALID_ID, title_ = R_INVALID_ID;
	std::array<Row, kMaxRows> rows_{};
	std::vector<Item> items_;
	size_t total_ = 0;
	int selected_ = 0;
	bool open_ = false;
	int generation_ = 0;
	std::shared_ptr<std::atomic<int>> latest_ = std::make_shared<std::atomic<int>>(0); // read by the search worker
	std::shared_ptr<const FileSnapshot> snapshot_;
	const void* snapshot_source_ = nullptr; // index identity the snapshot was made from
	size_t snapshot_count_ = 0;
};

} // namespace ed
