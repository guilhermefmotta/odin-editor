// The PROJECT FILES tree (layout: editor_workspace_with_permanent_file_tree_sidebar).
//
// Built from the workspace index, lazily: a folder gets its children the
// first time it is expanded, so a tree of 200k entries costs only what is
// shown. Chains of single-child folders collapse into one row ("src/main/java"),
// as in the Odin editor. A filter shows the matching files with their folders.
#pragma once

#include "app/module.hpp"
#include "core/raven.hpp"

#include <Raven.h>

#include <deque>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ed {

class Explorer : public Module {
public:
	using Module::Module;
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

private:
	struct Node {
		std::string path; // relative; the deepest folder of a compacted chain
		std::string label;
		bool is_dir = false;
		bool populated = false;
		Rid item = R_INVALID_ID;
		Rid placeholder = R_INVALID_ID;
		bool linked = false; // a root a Claude session linked (its chip stays through badge updates)
		int worktree = -1;          // a nested worktree: its index in Workspace::roots()
		int worktree_group = -1;    // the "⎇ worktrees" row: the index of the root it belongs to
	};

	void build_children_index();
	void add_children(Node* parent, Rid parent_item, const std::string& folder);
	// the "⎇ worktrees" row of a root (its index), first among its children; none without worktrees
	void add_worktree_group(Rid parent_item, int root);
	// the root index of a node that is a nested worktree or its group row, -1 otherwise
	int selected_worktree() const;
	int selected_worktree_group() const;
	Node* add_node(Rid parent_item, const std::string& path, bool is_dir);
	void populate(Node* node);
	void check_expanded();
	void apply_filter();
	void apply_badge(Node& node);
	Node* selected() const;
	std::string target_folder() const; // where "new file" goes
	void new_entry(bool folder);
	bool is_root(const Node& node) const;
	void rename_selected();
	void delete_selected();
	void collapse_all();
	void open_context_menu(float x, float y);

	static void on_activated(Rid tree, Rid item, void* user_data);
	static void on_context(Rid tree, Rid item, float x, float y, void* user_data);
	static int on_tree_event(Rid tree, const REvent* event, void* user_data);
	static void on_filter_changed(Rid input, const char* text, void* user_data);

	Rid tree_ = R_INVALID_ID, filter_ = R_INVALID_ID, root_label_ = R_INVALID_ID, branch_label_ = R_INVALID_ID;
	Rid menu_ = R_INVALID_ID;
	std::deque<Node> nodes_;                                     // stable addresses (item user handles)
	std::unordered_map<std::string, std::vector<int>> children_; // folder -> entry indexes
	std::unordered_map<std::string, Node*> by_path_;
	std::vector<Node*> pending_;                                 // folders shown but not populated
	std::unordered_map<std::string, char> git_;
	std::string filter_text_;
	Timer filter_timer_;
};

} // namespace ed
