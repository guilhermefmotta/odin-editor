// A list of places in files, grouped by file, in a tab of the bottom panel:
// Problems, References, Symbols... Activating a row opens the file there.
#pragma once

#include <Raven.h>

#include <deque>
#include <filesystem>
#include <string>
#include <vector>

namespace ed {
class EditorApp;
}

namespace ed::lsp {

namespace fs = std::filesystem;

struct Location {
	fs::path path;
	int line = 0, column = 0; // column in bytes
	int length = 0;           // bytes to select, 0 for none
	std::string text;         // the line, or a message
	char severity = 0;        // 'E', 'W', 'I' for problems; 0 otherwise
};

class LocationPanel {
public:
	LocationPanel(EditorApp& app, std::string title);
	~LocationPanel();
	LocationPanel(const LocationPanel&) = delete;
	LocationPanel& operator=(const LocationPanel&) = delete;

	// replaces the rows; shows the tab (and the bottom panel) when `reveal`
	void set(std::vector<Location> locations, bool reveal);
	bool exists() const { return tree_ != R_INVALID_ID; }
	const std::string& title() const { return title_; }

private:
	void ensure_tab();
	static void on_activated(Rid tree, Rid item, void* user_data);
	static void on_destroyed(Rid widget, void* user_data);

	EditorApp& app_;
	std::string title_;
	Rid tree_ = R_INVALID_ID;
	std::deque<Location> rows_; // stable addresses for item handles
};

} // namespace ed::lsp
