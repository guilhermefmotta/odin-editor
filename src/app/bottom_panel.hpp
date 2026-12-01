// The tabs of the bottom panel (TabView "bottom.tabs"): who decides what
// closing a tab means. Every tab shows its ✕ (Raven patch 0023); a close (the
// ✕, a middle click, the tab's menu: Close / Close Others / Close All) goes to
// the page's owner:
//   - kept pages (Debug Console, LSP Log, Problems, References...): the tab is
//     only taken out of the bar, the widget lives on with its owner, which puts
//     it back with show() the next time it has something to show;
//   - pages with a close handler (terminals): the handler may refuse (a running
//     program, the user said no); otherwise the page is destroyed;
//   - any other page is destroyed.
// When the last tab goes the panel collapses. No Rid is ever left dangling: a
// kept page is never destroyed here, a destroyed page is forgotten.
// No dependency on the application: the unit tests drive it headless.
#pragma once

#include <Raven.h>

#include <functional>
#include <string>
#include <unordered_map>

namespace ed {

class BottomPanel {
public:
	// true: the page may go (it is destroyed); false: it stays
	using CloseHandler = std::function<bool(Rid page)>;

	BottomPanel() = default;
	~BottomPanel();
	BottomPanel(const BottomPanel&) = delete;
	BottomPanel& operator=(const BottomPanel&) = delete;

	// the tab view, and what shows / collapses the panel around it
	void attach(Rid tabs, std::function<void(bool visible)> set_visible);
	Rid tabs() const { return tabs_; }

	// a page its owner keeps: closing its tab hides it (taken out of the bar, not destroyed)
	void keep(Rid page, std::string title);
	// a page closed through its owner (destroyed when the handler says yes)
	void on_close(Rid page, CloseHandler handler);
	// the page is gone (its owner destroyed it): forget it
	void forget(Rid page);

	// puts the page in the bar (back, with its last title) if it is not there, shows the panel and the tab
	void show(Rid page);
	// adds the page's tab without showing it; title remembered for a kept page
	void add(Rid page, const std::string& title);
	// the page has a tab in the bar now
	bool shown(Rid page) const;
	// the title of the page's tab, remembered while it is out of the bar
	void set_title(Rid page, const std::string& title);

	// what a click on ✕ does; true when the tab left the bar
	bool close(Rid page);
	void close_others(Rid page);
	void close_all();
	// the page of the active tab (R_INVALID_ID when none)
	Rid active() const;
	int count() const;
	// collapses the panel when no tab is left
	void collapse_if_empty();

private:
	struct Entry {
		bool kept = false;
		std::string title;
		CloseHandler handler;
	};
	static int on_tab_close(Rid tabs, int index, Rid content, void* user_data);
	void prune();

	Rid tabs_ = R_INVALID_ID;
	std::function<void(bool)> set_visible_;
	std::unordered_map<Rid, Entry> pages_;
};

} // namespace ed
