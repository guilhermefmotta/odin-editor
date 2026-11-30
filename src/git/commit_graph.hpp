// The history of the repository as a graph: a custom-painted, virtualized list
// (only the rows on screen are drawn), lanes in colors, refs as chips. It
// scrolls by itself and asks for the next page when the end comes into view.
#pragma once

#include "git/git_model.hpp"

#include <Raven.h>

#include <functional>
#include <set>
#include <string>
#include <vector>

namespace ed {

class CommitGraphView {
public:
	CommitGraphView();
	~CommitGraphView();
	CommitGraphView(const CommitGraphView&) = delete;
	CommitGraphView& operator=(const CommitGraphView&) = delete;

	Rid widget() const { return widget_; }

	// replaces the commits; the selection follows its hash. `more`: older commits can be loaded
	void set_commits(std::vector<gitmodel::GraphCommit> commits, bool more);
	const std::vector<gitmodel::GraphCommit>& commits() const { return commits_; }
	const gitmodel::GraphCommit* selected() const;
	void set_empty_text(std::string text);
	void select_row(int index) { select(index, true); }
	// branches checked out in another worktree (their pill says so)
	void set_worktree_branches(std::set<std::string> branches);
	// the remotes' names ("origin"): "origin/main" is a remote's branch
	void set_remotes(std::set<std::string> remotes);

	std::function<void(const gitmodel::GraphCommit&)> on_select; // single click, arrows
	std::function<void(const gitmodel::GraphCommit&)> on_open;   // double click, Enter
	std::function<void(float x, float y)> on_context;             // right click (window coordinates)
	std::function<void()> on_more;                                // the end is in view and `more`

private:
	static void paint(Rid widget, RPainter* painter, float width, float height, void* user_data);
	static int event(Rid widget, const REvent* event, void* user_data);
	void paint_row(RPainter* painter, size_t index, float y, float width) const;
	void select(int index, bool notify);
	void scroll_by(float dy);
	void clamp_scroll();
	void ensure_visible(int index);
	void check_more();

	Rid widget_ = R_INVALID_ID;
	Rid font_ = R_INVALID_ID;
	std::vector<gitmodel::GraphCommit> commits_;
	std::vector<gitmodel::GraphRow> rows_;
	std::string empty_text_ = "No history";
	std::set<std::string> worktree_branches_;
	std::set<std::string> remotes_ = { "origin", "upstream" };
	bool more_ = false, asked_more_ = false;
	int selected_ = -1, hovered_ = -1;
	float scroll_ = 0.0f, view_height_ = 0.0f;
};

} // namespace ed
