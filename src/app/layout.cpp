#include "app/layout.hpp"

#include "app/editor_app.hpp"
#include "core/draggable.hpp"
#include "core/files.hpp"
#include "core/raven.hpp"
#include "features/global_search.hpp"
#include "git/git.hpp"

namespace ed {

Layout::Layout(EditorApp& app) : Module(app) {}
Layout::~Layout() = default;

void Layout::init() {
	sidebar_box_ = app_.widget("sidebar.box");
	outline_panel_ = app_.widget("outline.panel");
	bottom_ = app_.widget("bottom");
	bottom_tabs_ = app_.widget("bottom.tabs");
	Rwindow_set_resize_callback(app_.window(), &Layout::on_resize, this);

	// the tool views float over the editor panes, in the overlay of the find widget.
	// Built before the other modules start: they fill app.widget("sb.git") etc.
	const Rid find = app_.widget("findwidget");
	const Rid overlay = find != R_INVALID_ID ? Rwidget_get_parent(find) : R_INVALID_ID;
	const std::string ui = files::generic(app_.ui_dir());
	panels_[0] = std::make_unique<ModalPanel>(overlay, ui, "Search in Files", "search", "sb.search");
	panels_[1] = std::make_unique<ModalPanel>(overlay, ui, "Git Studio", "git", "sb.git");
	panels_[2] = std::make_unique<ModalPanel>(overlay, ui, "Debugger", "bug", "sb.debug");
	panels_[3] = std::make_unique<ModalPanel>(overlay, ui, "Claude Sessions", "sparkle", "sb.claude");
	const std::string search_xml = files::generic(app_.ui_dir() / "panels" / "search.xml");
	if (const Rid page = Rwidget_create_from_xml_file(search_xml.c_str()); page != R_INVALID_ID) {
		Rwidget_add_child(panel(ToolPanel::Search).content(), page);
		Rslot_set_fill(page, 1.0f);
	}
	panel(ToolPanel::Search).on_open = [this] { app_.global_search().focus(); };
	panel(ToolPanel::Git).on_open = [this] { app_.git().refresh(); };
	settings_ = std::make_unique<SettingsModal>(app_, overlay);
	open_tabs_ = std::make_unique<OpenTabs>(app_, overlay);
	if (app_.config().ui_scale != 1.0f) Rset_ui_scale(app_.config().ui_scale);

	auto& c = app_.commands();
	c.add("search.show", "Search in Files", "Mod+Shift+F", [this] { open_panel(ToolPanel::Search); });
	c.add("git.studio", "Git Studio", "Mod+Shift+G", [this] { toggle_panel(ToolPanel::Git); });
	c.add("debug.show", "Debugger", "Mod+Shift+D", [this] { toggle_panel(ToolPanel::Debug); });
	c.add("claude.sessions", "Claude Sessions", "Mod+Shift+C", [this] { toggle_panel(ToolPanel::Claude); });
	c.add("tabs.show", "Show Open Tabs...", "Mod+Shift+A", [this] { open_tabs(); });
	c.add("view.sidebar", "Toggle Explorer", "Mod+B", [this] { toggle_explorer(); });
	c.add("explorer.show", "Show Explorer", "Mod+;", [this] { show_explorer(true); });
	c.add("view.outline", "Toggle Outline Panel", "Mod+Alt+O", [this] { show_outline(!outline_wanted_); });
	c.add("view.bottom", "Toggle Bottom Panel", "Mod+J", [this] { show_bottom(!bottom_visible_); });
	// the old ids (keymaps, buttons, muscle memory): not listed in the palette (no title)
	c.add("sidebar.explorer", "", "", [this] { show_explorer(true); });
	c.add("sidebar.search", "", "", [this] { open_panel(ToolPanel::Search); });
	c.add("sidebar.git", "", "", [this] { open_panel(ToolPanel::Git); });
	c.add("sidebar.debug", "", "", [this] { open_panel(ToolPanel::Debug); });
	c.add("sidebar.claude", "", "", [this] { open_panel(ToolPanel::Claude); });
}

void Layout::open_panel(ToolPanel which, bool pin) { panel(which).open(pin); }

void Layout::open_settings() {
	if (settings_) settings_->open();
}

void Layout::open_tabs() {
	if (open_tabs_) open_tabs_->open();
}

void Layout::toggle_panel(ToolPanel which) {
	ModalPanel& p = panel(which);
	if (p.visible()) p.close();
	else p.open();
}

void Layout::show_explorer(bool visible) {
	explorer_wanted_ = visible;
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

void Layout::apply_responsive() {
	int width = 0, height = 0;
	Rwindow_get_size(app_.window(), &width, &height);
	const bool outline = outline_wanted_ && width >= kOutlineMinWidth;
	const bool explorer = explorer_wanted_ && width >= kSidebarMinWidth;
	if (outline != outline_visible_) {
		outline_visible_ = outline;
		set_visible(outline_panel_, outline);
	}
	if (explorer != explorer_visible_) {
		explorer_visible_ = explorer;
		// collapsed in its splitter: the editor takes the width, and gets it back when shown
		set_visible(sidebar_box_, explorer);
	}
	set_class(app_.widget("header.explorer"), "active", explorer_wanted_);
}

void Layout::on_resize(Rid, int, int, void* user_data) {
	static_cast<Layout*>(user_data)->apply_responsive();
	// moved panels stay inside the window (after the layout of the new size)
	post_ui([] { Draggable::clamp_all(); });
}

} // namespace ed
