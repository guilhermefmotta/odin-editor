// References, implementations and other lists of places in a modal over the
// editor (ui/panels/locations.xml) instead of a tab of the bottom panel:
// grouped by file, filtered as you type, Up / Down / Enter / Esc, dragged by
// its header. Opening a place closes it.
#pragma once

#include "lsp/location_panel.hpp"

#include <Raven.h>

#include <map>
#include <memory>
#include <string>
#include <vector>

namespace ed {

class EditorApp;
class Draggable;

namespace lsp {

class LocationPeek {
public:
	explicit LocationPeek(EditorApp& app);
	~LocationPeek();
	LocationPeek(const LocationPeek&) = delete;
	LocationPeek& operator=(const LocationPeek&) = delete;

	// title: "References"; subject: what they are of ("create_commit"), may be empty
	void show(const std::string& title, const std::string& subject, std::vector<Location> locations);
	void hide();
	bool visible() const { return visible_; }

private:
	bool build();
	void fill();
	void move(int delta);
	void open_selected(bool other_pane);
	// the lines around the selected place, in the preview under the list
	void preview_selected();
	void show_preview(const Location& location, const std::string& text);
	static void on_selection_changed(Rid tree, Rid item, void* user_data);
	static int on_filter_event(Rid input, const REvent* event, void* user_data);
	static void on_filter_changed(Rid input, const char* text, void* user_data);
	static void on_activated(Rid tree, Rid item, void* user_data);
	static void on_close(Rid button, void* user_data);

	EditorApp& app_;
	Rid box_ = R_INVALID_ID, title_ = R_INVALID_ID, count_ = R_INVALID_ID, subject_ = R_INVALID_ID;
	Rid filter_ = R_INVALID_ID, tree_ = R_INVALID_ID, preview_ = R_INVALID_ID;
	// files read for the preview (not open in a tab), by path
	std::map<std::string, std::shared_ptr<const std::string>> texts_;
	int preview_generation_ = 0;
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
	std::unique_ptr<Draggable> drag_;
	std::vector<Location> all_;
	std::vector<Rid> rows_;           // the leaf items in display order
	std::vector<const Location*> row_locations_;
	bool visible_ = false;
	Rid return_focus_ = R_INVALID_ID; // the editor that had the keyboard
};

} // namespace lsp
} // namespace ed
