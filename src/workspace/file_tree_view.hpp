// A tree of files and folders on a Raven TreeView, filled lazily: a folder gets
// its children when it is first opened (a placeholder row gives it its chevron
// until then). What the rows are comes from a TreeSource, so the same view
// shows the workspace's folders (FILE EXPLORER) and the projects Claude
// sessions work in (AI SESSIONS). It keeps the open folders across rebuilds,
// paints git badges the source gives, and reports activations and right clicks.
#pragma once

#include "core/raven.hpp"
#include "workspace/file_look.hpp"

#include <Raven.h>

#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace ed {

class EditorApp;

struct TreeRow {
	std::string key;   // unique in the tree (a workspace path, "p:/abs/path"...)
	std::string label; // what the row shows
	std::filesystem::path path; // on disk, when it is a file or folder
	bool is_dir = false;
	bool lazy = false;          // folders: children asked for when opened (else none, or `children`)
	std::string icon;           // an icon name; empty: a folder / the file's type
	uint32_t color = 0;         // 0xRRGGBB, 0 for the theme's
	int kind = 0;               // for the source (what the row is)
	int tag = -1;               // for the source (an index of its own)
	std::vector<TreeRow> children; // given at once (filter results): shown open
	int check = -1;             // a checkbox before the icon: -1 none, 0 off, 1 on, 2 mixed (the search scope)
	bool dim = false;           // drawn faded (a folder out of the search scope)
	std::string pill;           // a gray pill at the right end ("excluded"); folders only (files have git's)
};

class TreeSource {
public:
	virtual ~TreeSource() = default;
	virtual std::vector<TreeRow> roots() = 0;
	virtual std::vector<TreeRow> children(const TreeRow& parent) = 0;
	// a git letter for the row ('M', 'A', 'U', 'D', 'C'), 0 for none
	virtual char badge(const TreeRow&) const { return 0; }
	// a dim note at the right of the row ("11" files of a top folder), "" for none
	virtual std::string hint(const TreeRow&) const { return {}; }
};


class FileTreeView {
public:
	FileTreeView(EditorApp& app, Rid tree, TreeSource& source);
	~FileTreeView();
	FileTreeView(const FileTreeView&) = delete;
	FileTreeView& operator=(const FileTreeView&) = delete;

	Rid widget() const { return tree_; }
	// rows again from the source; folders that were open stay open
	void rebuild();
	// these keys open (and are populated) after the rebuild, top-down
	void rebuild(const std::vector<std::string>& open_too);
	void refresh_badges();
	// every tree's icons and colors again (the theme changed: its accent, its grays)
	static void restyle_all();
	void collapse_all();
	const TreeRow* selected() const;
	// Several rows can be selected (Mod+click toggles one, Shift+click a range)
	void set_multi_select(bool on);
	// these rows (keys) selected, the first as the primary (tests, the explorer's reveal of several)
	void select_keys(const std::vector<std::string>& keys);
	// the selected rows, top to bottom (one: the selection)
	std::vector<const TreeRow*> selection() const;
	// every row's check / dim / tag again from `fix`, without asking the source (the scope changed)
	void update_rows(const std::function<void(TreeRow&)>& fix);
	// opens every folder of the chain of keys and selects the last one
	void reveal(const std::vector<std::string>& keys);
	// the open file's chain of keys (its folders, then itself): drawn in the accent, the file as
	// the selection; empty: none
	void set_active(std::vector<std::string> keys);
	size_t top_level_count() const { return top_level_; }
	// the selection moved `delta` rows among the rows shown (open folders' children), the first row
	// when none is selected; true when a row is selected afterwards (the Files modal's arrow keys)
	bool step(int delta);
	// the first file row shown, top to bottom (Enter in a filter with nothing selected); null: none
	const TreeRow* first_file() const;
	// every row shown (filter results, open folders' children), top to bottom, with its depth (tests)
	void each_row(const std::function<void(const TreeRow&, int depth)>& visit) const;

	std::function<void(const TreeRow&)> on_open;                       // a file activated
	std::function<void()> on_select;                                    // the selection changed
	std::function<void(const TreeRow* row, float x, float y)> on_context; // right click (row may be null)
	std::function<void(const TreeRow& row)> on_check;                    // a row's checkbox clicked
	std::function<bool(const REvent& event)> on_key;                     // a key on the tree, before it: true takes it

private:
	struct Node {
		TreeRow row;
		Rid item = R_INVALID_ID;
		Rid placeholder = R_INVALID_ID;
		bool populated = false;
		bool shown_open = false; // the folder icon drawn: open or closed
	};
	Node* add(Rid parent_item, TreeRow row);
	void populate(Node* node);
	void check_expanded();
	void apply_look(Node& node);
	std::vector<Rid> shown_items() const; // the rows on screen when scrolled to (open folders' children)
	void refresh_folder_icons();
	std::vector<std::string> active_; // folders, then the file

	static void on_activated(Rid tree, Rid item, void* user_data);
	static void on_selected(Rid tree, Rid item, void* user_data);
	static void on_context_cb(Rid tree, Rid item, float x, float y, void* user_data);
	static void on_check_cb(Rid tree, Rid item, void* user_data);
	static int on_event(Rid tree, const REvent* event, void* user_data);

	EditorApp& app_;
	Rid tree_;
	TreeSource& source_;
	std::deque<Node> nodes_; // stable addresses: item user handles
	std::unordered_map<std::string, Node*> by_key_;
	std::vector<Node*> pending_;
	size_t top_level_ = 0;
};

} // namespace ed
