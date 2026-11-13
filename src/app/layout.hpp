// The regions of the workspace: activity rail, sidebar pages, outline panel,
// bottom panel. Every panel sits in a splitter (resizable); the responsive
// rules hide the outline, then the sidebar, on narrow windows (DESIGN.md:
// "the inspector collapses on compact screens"). What the user turned off
// stays off.
#pragma once

#include "app/module.hpp"

#include <Raven.h>

namespace ed {

enum class SidebarPage { Explorer = 0, Search = 1, Git = 2, Debug = 3, Claude = 4 };

class Layout : public Module {
public:
	using Module::Module;
	void init() override;

	void show_sidebar(SidebarPage page); // a second click on the page in front hides the sidebar
	void reveal_sidebar(SidebarPage page); // shows the page, never hides
	void toggle_sidebar();
	void show_outline(bool visible);
	bool outline_visible() const { return outline_visible_; }
	void show_bottom(bool visible);
	bool bottom_visible() const { return bottom_visible_; }
	SidebarPage sidebar_page() const { return page_; }
	Rid bottom_tabs() const { return bottom_tabs_; }

	// the widths at which panels fold
	static constexpr int kOutlineMinWidth = 1180;
	static constexpr int kSidebarMinWidth = 760;
	void apply_responsive();

private:
	static void on_resize(Rid window, int width, int height, void* user_data);
	void update_activity_buttons();

	Rid sidebar_ = R_INVALID_ID, sidebar_box_ = R_INVALID_ID, outline_panel_ = R_INVALID_ID;
	Rid bottom_ = R_INVALID_ID, bottom_tabs_ = R_INVALID_ID;
	SidebarPage page_ = SidebarPage::Explorer;
	bool sidebar_wanted_ = true, outline_wanted_ = false; // the right outline: off (the sidebar has one)
	bool sidebar_visible_ = true, outline_visible_ = true, bottom_visible_ = false;
};

} // namespace ed
