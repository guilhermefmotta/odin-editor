// The regions of the workspace: the explorer panel (left, resizable, Mod+B),
// the editor panes, the bottom panel, and the tool views shown as modals over
// the editor (core/modal_panel): Search, Git Studio, Debugger, Claude sessions.
// Every docked panel sits in a splitter; on narrow windows the explorer folds
// (what the user turned off stays off).
#pragma once

#include "app/bottom_panel.hpp"
#include "app/module.hpp"
#include "core/modal_panel.hpp"
#include "app/settings_modal.hpp"
#include "editor/open_tabs.hpp"

#include <Raven.h>

#include <array>
#include <memory>

namespace ed {

// the tool views, each a modal over the editor
enum class ToolPanel { Search = 0, Git = 1, Debug = 2, Claude = 3 };

class Layout : public Module {
public:
	explicit Layout(EditorApp& app);
	~Layout() override;
	void init() override;

	// the modal of a tool view; open() also runs what refreshes it
	ModalPanel& panel(ToolPanel which) { return *panels_[static_cast<size_t>(which)]; }
	void open_panel(ToolPanel which, bool pin = false);
	void toggle_panel(ToolPanel which);
	// Settings (Mod+,) and Show Open Tabs (Mod+Shift+A), modals as well
	void open_settings(int section = -1);
	void open_tabs();

	// the explorer panel
	void show_explorer(bool visible);
	void toggle_explorer() { show_explorer(!explorer_wanted_); }
	bool explorer_visible() const { return explorer_visible_; }
	bool explorer_wanted() const { return explorer_wanted_; }

	void show_outline(bool visible);
	bool outline_visible() const { return outline_visible_; }
	void show_bottom(bool visible);
	bool bottom_visible() const { return bottom_visible_; }
	Rid bottom_tabs() const { return bottom_tabs_; }
	// who closes what in the bottom panel (app/bottom_panel.hpp)
	BottomPanel& bottom() { return bottom_panel_; }
	// Mod+J: hides the panel, or shows it (a terminal when it has no tab)
	void toggle_bottom();
	// the bottom panel takes the editor's height too (and gives it back)
	void toggle_bottom_maximized();
	bool bottom_maximized() const { return bottom_maximized_; }

	// the widths at which panels fold
	static constexpr int kOutlineMinWidth = 1180;
	static constexpr int kSidebarMinWidth = 760;
	void apply_responsive();
	// Zen mode: only the active editor (or session), centered at [zen] max_width columns
	void toggle_zen();
	bool zen() const { return zen_; }

private:
	static void on_resize(Rid window, int width, int height, void* user_data);
	static int on_bottom_event(Rid widget, const REvent* event, void* user_data);
	void set_bottom_maximized(bool maximized);

	Rid sidebar_box_ = R_INVALID_ID, outline_panel_ = R_INVALID_ID;
	Rid bottom_ = R_INVALID_ID, bottom_tabs_ = R_INVALID_ID;
	BottomPanel bottom_panel_;
	Rid bottom_menu_ = R_INVALID_ID; // Close / Close Others / Close All
	Rid bottom_menu_page_ = R_INVALID_ID;
	bool bottom_maximized_ = false;
	std::array<std::unique_ptr<ModalPanel>, 4> panels_;
	std::unique_ptr<SettingsModal> settings_;
	std::unique_ptr<OpenTabs> open_tabs_;
	bool explorer_wanted_ = true, outline_wanted_ = false; // the right outline: off (the explorer has one)
	bool explorer_visible_ = true, outline_visible_ = true, bottom_visible_ = false;
	// Zen mode and what it hid, to put back exactly
	bool zen_ = false;
	struct ZenSaved {
		bool explorer = true, outline = false, bottom = false, pane1 = false;
	} zen_saved_;
	void fit_zen();
};

} // namespace ed
