// The menus of the application, in the bar at the top of the screen (macOS only: elsewhere the command
// palette is the way to every command). Its entries are commands of the registry, with their shortcuts.
#pragma once

#include "core/raven.hpp"

#include <Raven.h>

#include <deque>
#include <string>

namespace ed {

class EditorApp;

class MenuBar {
public:
	explicit MenuBar(EditorApp& app) : app_(app) {}
	void init();
	// the entries as text (tests): "Agent / Stop  ⌘." a line each
	std::string dump() const;

private:
	struct Entry {
		MenuBar* self = nullptr;
		std::string command, title, path;
		Rid item = R_INVALID_ID;
	};
	void show_shortcuts(); // the ones in effect (keybindings.json)
	EditorApp& app_;
	Rid bar_ = R_INVALID_ID;
	std::deque<Entry> entries_; // stable addresses: the callbacks point at them
};

} // namespace ed
