// The place switcher (docs/plans/multitasking.md B2c, M6; ui/panels/switcher.xml): a compact HUD over the
// window listing the places most recently used across every workspace (nav/places: sessions and
// workspaces, newest first), each with its bot's face, its title, its workspace, its activity's mark
// (activity/activity_hub: needs you, working, done-unread...). Then the workspaces and open sessions not
// visited yet, so typing finds any of them (fzf's ranking: core/fuzzy, ties in MRU order).
//
// Opened by its keys (Ctrl+R) with Ctrl held: the place before this one is selected, R again steps down
// (Shift+R up), releasing Ctrl goes there (VS Code's quick navigate). Otherwise (the palette, typing in its
// filter): ↑↓ move, Enter goes, Esc closes.
#pragma once

#include "core/raven.hpp"
#include "nav/place_model.hpp"

#include <Raven.h>

#include <memory>
#include <string>
#include <vector>

namespace ed {

class EditorApp;
class ModalPanel;
class Places;
class RichList;

class Switcher {
public:
	Switcher(EditorApp& app, Places& places);
	~Switcher();

	// `quick`: Ctrl is held (its release goes to the selection)
	void open(bool quick);
	void close();
	bool is_open() const;
	// the selection moved by one (R again, Shift+R)
	void step(int delta);
	// goes to the selected place
	void go();
	// quick mode: Ctrl let go (a key-up the window saw) goes to the selection; true when taken
	bool quick_release(const REvent& e);
	// tests: rows, filter:<text>, select:<n>, enter, step, step-back, release, close
	void test(const std::string& what);

private:
	struct Entry {
		nav::Place place;
		std::string text; // what the filter matches: title, workspace, folder, bot
	};
	bool build();
	void collect();
	void fill();
	bool on_key(const REvent& e);
	static int on_root_event(Rid widget, const REvent* event, void* user_data);

	EditorApp& app_;
	Places& places_;
	std::unique_ptr<ModalPanel> modal_;
	std::unique_ptr<RichList> list_;
	Rid root_ = R_INVALID_ID, filter_ = R_INVALID_ID, hint_ = R_INVALID_ID;
	std::vector<Entry> entries_;    // every place listed, in MRU order
	std::vector<size_t> shown_;     // the rows: indices into entries_
	bool quick_ = false, filling_ = false;
	char swallow_ = 0;
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace ed
