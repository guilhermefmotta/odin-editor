// Settings › Sidebar: every panel of the sidebar on one inset grouped list (macOS' System
// Settings), each with its switch (off: hidden, out of the layout, doing no work); a row
// dragged (or ⌥↑ / ⌥↓ on the selected one) moves the panel; "Reset to Default" brings
// the default set and order back. Applied at once and written to [sidebar] in the user's
// editor.toml (workspace/explorer.cpp, workspace/sidebar_layout.hpp).
#pragma once

#include "core/rich_list.hpp"

#include <Raven.h>

#include <memory>
#include <string>
#include <vector>

namespace ed {

class EditorApp;

class SidebarPage {
public:
	// `scope`: the settings' widgets (the page's are named set.sidebar.*)
	SidebarPage(EditorApp& app, Rid scope);
	~SidebarPage();
	SidebarPage(const SidebarPage&) = delete;
	SidebarPage& operator=(const SidebarPage&) = delete;

	void fill();

private:
	void move_selected(int delta);
	static void on_reset(Rid button, void* user_data);

	EditorApp& app_;
	Rid scope_ = R_INVALID_ID;
	RichList list_;
	std::vector<std::string> ids_; // the rows' panels (row i + 1: the first row is the caption)
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace ed
