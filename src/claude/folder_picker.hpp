// Where a new AI session runs, and on which engine: a modal with the engines as a
// segmented control (the default one picked; what is found of each under it), the
// recent repositories and worktrees (the current file's first), filtered as you
// type, plus Browse... for any folder. The chosen folder and engine are handed
// back; the session then opens as its own context.
#pragma once

#include "engine/engine_picker.hpp"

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

	// candidates: most relevant first (duplicates and missing folders dropped here); `engine`:
	// the engine picked first ("" the default one)
	void open(std::vector<fs::path> candidates, const std::string& engine, std::function<void(fs::path, std::string)> chosen);
	// the engine picked now (tests, screenshots)
	std::string engine() const { return engines_.selected_id(); }

private:
	bool build();
	void fill();
	void move(int delta);
	void accept();
	void choose(const fs::path& folder);
	void show_selected();
	void fill_engines();  // the segmented control from the registry and what the detector found
	void show_engine();   // the segments' state, the status line under them
	struct Segment {
		FolderPicker* self;
		int index;
	};
	std::vector<std::unique_ptr<Segment>> segments_;
	std::vector<Rid> segment_buttons_;
	engine::EnginePicker engines_;
	std::string wanted_engine_;
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
	static const char* on_item_text(Rid list, int index, void* user_data);
	static int on_filter_event(Rid input, const REvent* event, void* user_data);
	static void on_filter_changed(Rid input, const char* text, void* user_data);
	static void on_activated(Rid list, int index, void* user_data);
	static void on_selection(Rid list, int index, void* user_data);
	static void on_browse(Rid button, void* user_data);
	static void on_clone(Rid button, void* user_data);

	EditorApp& app_;
	std::unique_ptr<ModalPanel> panel_;
	Rid filter_ = R_INVALID_ID, list_ = R_INVALID_ID, path_ = R_INVALID_ID, browse_ = R_INVALID_ID;
	Rid engines_box_ = R_INVALID_ID, engine_status_ = R_INVALID_ID;
	std::vector<fs::path> candidates_;
	std::vector<size_t> shown_;
	std::vector<std::string> texts_;
	std::function<void(fs::path, std::string)> chosen_;
};

} // namespace claude
} // namespace ed
