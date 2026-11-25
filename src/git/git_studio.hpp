// The Git Studio sidebar page: sections Unmerged / Staged / Modified / Untracked in a
// (virtualized) tree, actions on the selection, commit box, recent commits, branch picker.
#pragma once

#include "git/git_model.hpp"

#include "core/draggable.hpp"

#include <Raven.h>

#include <deque>
#include <memory>
#include <string>
#include <vector>

namespace ed {

class EditorApp;
class Git;

class GitStudio {
public:
	GitStudio(EditorApp& app, Git& git) : app_(app), git_(git) {}
	void init();

	void update(); // the status of Git changed
	std::string message() const;
	void clear_message();
	void set_output(const std::string& text);
	// the operation in progress: its banner (line "" hides it)
	void set_operation(const std::string& line, const gitmodel::Operation& op, int conflicts);

	void stage_selection();
	void unstage_selection();
	void discard_selection();
	void diff_selection(); // a conflict opens the resolver
	void open_branch_picker();

private:
	enum class Section { Unmerged, Staged, Modified, Untracked };
	struct Row {
		Section section;
		std::string path;
		bool is_header = false;
	};

	std::vector<const Row*> selection() const;
	void activate(const Row& row);
	void fill_branches();
	void choose_branch(int index);

	static void on_activated(Rid tree, Rid item, void* user_data);
	static int on_tree_event(Rid tree, const REvent* event, void* user_data);
	static void on_context(Rid tree, Rid item, float x, float y, void* user_data);
	static void on_branch_filter(Rid input, const char* text, void* user_data);
	static void on_branch_activated(Rid list, int index, void* user_data);

	EditorApp& app_;
	Git& git_;
	Rid root_ = R_INVALID_ID, tree_ = R_INVALID_ID, message_ = R_INVALID_ID;
	Rid repo_ = R_INVALID_ID, branch_ = R_INVALID_ID, staged_ = R_INVALID_ID, output_ = R_INVALID_ID;
	Rid conflicts_chip_ = R_INVALID_ID, conflicts_ = R_INVALID_ID, mergebar_ = R_INVALID_ID, menu_ = R_INVALID_ID;
	Rid branches_popup_ = R_INVALID_ID, branches_filter_ = R_INVALID_ID, branches_list_ = R_INVALID_ID;
	std::unique_ptr<Draggable> branches_drag_; // by its frame and title
	std::deque<Row> rows_; // stable: tree items point at them
	struct BranchRow {
		std::string name;
		bool remote, current;
	};
	std::vector<BranchRow> branches_, shown_branches_;
};

} // namespace ed
