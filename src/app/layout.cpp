#include "app/layout.hpp"

#include "app/editor_app.hpp"
#include "core/draggable.hpp"
#include "core/raven.hpp"
#include "features/global_search.hpp"
#include "git/git.hpp"

#include <iterator>

namespace ed {

namespace {
constexpr const char* kActivityButtons[] = { "act.explorer", "act.search", "act.git", "act.debug", "act.claude" };
}

void Layout::init() {
	sidebar_ = app_.widget("sidebar");
	sidebar_box_ = app_.widget("sidebar.box");
	outline_panel_ = app_.widget("outline.panel");
	bottom_ = app_.widget("bottom");
	bottom_tabs_ = app_.widget("bottom.tabs");
	Rwindow_set_resize_callback(app_.window(), &Layout::on_resize, this);

	auto& c = app_.commands();
	c.add("sidebar.explorer", "Show Explorer", "Mod+;", [this] { show_sidebar(SidebarPage::Explorer); });
	c.add("sidebar.search", "Search in Files", "Mod+Shift+F", [this] {
		reveal_sidebar(SidebarPage::Search);
		app_.global_search().focus();
	});
	c.add("sidebar.git", "Git Studio", "Mod+Shift+G", [this] {
		show_sidebar(SidebarPage::Git);
		app_.git().refresh();
	});
	c.add("sidebar.debug", "Debugger", "Mod+Shift+D", [this] { show_sidebar(SidebarPage::Debug); });
	c.add("sidebar.claude", "Claude Code Sessions", "Mod+Shift+C", [this] { show_sidebar(SidebarPage::Claude); });
	c.add("view.sidebar", "Toggle Sidebar", "Mod+Alt+B", [this] { toggle_sidebar(); });
	c.add("view.outline", "Toggle Outline Panel", "Mod+Alt+O", [this] { show_outline(!outline_wanted_); });
	c.add("view.bottom", "Toggle Bottom Panel", "Mod+J", [this] { show_bottom(!bottom_visible_); });
	update_activity_buttons();
}

void Layout::show_sidebar(SidebarPage page) {
	// clicking the page already in front folds the sidebar, as in VS Code and Zed
	if (sidebar_visible_ && sidebar_wanted_ && page_ == page) sidebar_wanted_ = false;
	else sidebar_wanted_ = true;
	page_ = page;
	Rswitcher_set_index(sidebar_, static_cast<int>(page));
	update_activity_buttons();
	apply_responsive();
}

void Layout::reveal_sidebar(SidebarPage page) {
	sidebar_wanted_ = true;
	page_ = page;
	Rswitcher_set_index(sidebar_, static_cast<int>(page));
	update_activity_buttons();
	apply_responsive();
}

void Layout::toggle_sidebar() {
	sidebar_wanted_ = !sidebar_wanted_;
	update_activity_buttons();
	apply_responsive();
}

void Layout::show_outline(bool visible) {
	outline_wanted_ = visible;
	apply_responsive();
}

void Layout::show_bottom(bool visible) {
	bottom_visible_ = visible;
	set_visible(bottom_, visible);
}

void Layout::update_activity_buttons() {
	for (int i = 0; i < static_cast<int>(std::size(kActivityButtons)); ++i) {
		set_class(app_.widget(kActivityButtons[i]), "active", sidebar_wanted_ && i == static_cast<int>(page_));
	}
}

void Layout::apply_responsive() {
	int width = 0, height = 0;
	Rwindow_get_size(app_.window(), &width, &height);
	const bool outline = outline_wanted_ && width >= kOutlineMinWidth;
	const bool sidebar = sidebar_wanted_ && width >= kSidebarMinWidth;
	if (outline != outline_visible_) {
		outline_visible_ = outline;
		set_visible(outline_panel_, outline);
	}
	if (sidebar != sidebar_visible_) {
		sidebar_visible_ = sidebar;
		set_visible(sidebar_box_, sidebar);
	}
}

void Layout::on_resize(Rid, int, int, void* user_data) {
	static_cast<Layout*>(user_data)->apply_responsive();
	// moved panels stay inside the window (after the layout of the new size)
	post_ui([] { Draggable::clamp_all(); });
}

} // namespace ed
