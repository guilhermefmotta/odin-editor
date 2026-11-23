// "Show Open Tabs" (Mod+Shift+A): every open tab of both panes — files, Claude
// sessions, diffs — most recently used first, in a modal: filter as you type,
// Up / Down, Enter switches to it, Mod+W or Delete closes the selected tab
// (unsaved edits are asked about), Esc closes the list.
#pragma once

#include <Raven.h>

#include <memory>
#include <string>
#include <vector>

namespace ed {

class EditorApp;
class ModalPanel;

class OpenTabs {
public:
	OpenTabs(EditorApp& app, Rid overlay);
	~OpenTabs();
	OpenTabs(const OpenTabs&) = delete;
	OpenTabs& operator=(const OpenTabs&) = delete;

	void open();

private:
	struct Row {
		Rid content = R_INVALID_ID;
		std::string text;   // shown
		std::string search; // lower case: name + folder
	};
	bool build();
	void collect(); // all tabs, MRU order
	void fill();    // the rows that pass the filter
	void move(int delta);
	void activate();
	void close_selected();
	Rid selected_content() const;

	static int on_key(Rid widget, const REvent* event, void* user_data);
	static void on_filter(Rid input, const char* text, void* user_data);
	static void on_activated(Rid list, int index, void* user_data);

	EditorApp& app_;
	std::unique_ptr<ModalPanel> modal_;
	Rid root_ = R_INVALID_ID, filter_ = R_INVALID_ID, list_ = R_INVALID_ID, count_ = R_INVALID_ID;
	std::vector<Row> all_;
	std::vector<size_t> shown_; // indexes into all_
};

} // namespace ed
