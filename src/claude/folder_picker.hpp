// Where a new Claude session runs: a modal listing recent repositories and
// worktrees (the current file's first), filtered as you type, plus Browse...
// for any folder. The chosen folder is handed back; the session then opens as
// its own context.
#pragma once

#include <Raven.h>

#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace ed {

class EditorApp;
class ModalPanel;

namespace claude {

namespace fs = std::filesystem;

class FolderPicker {
public:
	explicit FolderPicker(EditorApp& app);
	~FolderPicker();
	FolderPicker(const FolderPicker&) = delete;
	FolderPicker& operator=(const FolderPicker&) = delete;

	// candidates: most relevant first (duplicates and missing folders dropped here)
	void open(std::vector<fs::path> candidates, std::function<void(fs::path)> chosen);

private:
	bool build();
	void fill();
	void move(int delta);
	void accept();
	void choose(const fs::path& folder);
	void show_selected();
	static const char* on_item_text(Rid list, int index, void* user_data);
	static int on_filter_event(Rid input, const REvent* event, void* user_data);
	static void on_filter_changed(Rid input, const char* text, void* user_data);
	static void on_activated(Rid list, int index, void* user_data);
	static void on_selection(Rid list, int index, void* user_data);
	static void on_browse(Rid button, void* user_data);

	EditorApp& app_;
	std::unique_ptr<ModalPanel> panel_;
	Rid filter_ = R_INVALID_ID, list_ = R_INVALID_ID, path_ = R_INVALID_ID, browse_ = R_INVALID_ID;
	std::vector<fs::path> candidates_;
	std::vector<size_t> shown_;
	std::vector<std::string> texts_;
	std::function<void(fs::path)> chosen_;
};

} // namespace claude
} // namespace ed
