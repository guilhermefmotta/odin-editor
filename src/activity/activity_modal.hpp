// The Activity modal (docs/plans/multitasking.md B1b; ui/panels/activity.xml): the activity hub's items
// across every workspace, one row each, grouped by state (needs you, error, stuck, working, queued,
// done-unread; idle sessions are not listed), with the bot's face, its session's title, its workspace
// and folder, what it does now, how long, the engine / model that runs it, and inline actions.
// Keyboard-first: ↑↓ move, Enter jumps (its workspace, its tab, the card that waits), A allow, D deny,
// S stop, R mark read, Space a preview of its last lines, Tab the next group, letters filter, Esc
// closes. It pins like the Board (the control tower over the editor while bots work).
#pragma once

#include "core/raven.hpp"

#include <Raven.h>

#include <memory>
#include <string>
#include <vector>

namespace ed {

class EditorApp;
class ActivityHub;
class ModalPanel;
class RichList;

class ActivityModal {
public:
	ActivityModal(EditorApp& app, ActivityHub& hub);
	~ActivityModal();

	void open();
	void close();
	bool is_open() const;
	// the hub's model changed: the rows again (while shown)
	void changed();
	// tests: "dump" (the rows), "select:<n>", "key:<a|d|s|r|space|tab|enter>", "filter:<text>", "preview"
	void test(const std::string& what);

private:
	bool build();
	void fill();
	void act_selected(const std::string& action);
	void next_group();
	void toggle_preview();
	void show_preview();
	std::string selected_id() const;
	bool on_key(const REvent& e);

	EditorApp& app_;
	ActivityHub& hub_;
	std::unique_ptr<ModalPanel> modal_;
	std::unique_ptr<RichList> list_;
	Rid root_ = R_INVALID_ID, filter_ = R_INVALID_ID, count_ = R_INVALID_ID;
	Rid preview_box_ = R_INVALID_ID, preview_ = R_INVALID_ID, preview_title_ = R_INVALID_ID;
	bool preview_on_ = false;
	bool filling_ = false;
	char swallow_ = 0; // a character put in the filter from a key the list got: its text event is dropped
	std::string selected_;
	std::vector<std::string> ids_; // the rows' item ids ("" a group's header)
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace ed
