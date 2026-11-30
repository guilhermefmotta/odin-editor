// Settings > Keyboard Shortcuts: every command with its shortcuts, grouped (macOS'
// inset grouped rows, the keys as key caps). Search by text or by pressing the keys
// ("Record Keys"); a click on a row (or a key cap) waits for the new keys, says which
// command already has them (Replace / Keep Both / Cancel) and which ones the system
// keeps. What differs from the defaults is written to <config>/keybindings.json and
// applies at once (core/command_registry rebinds the window).
#pragma once

#include "core/rich_list.hpp"

#include <Raven.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace ed {

class EditorApp;

class ShortcutsPage {
public:
	// `scope`: the settings' widgets (the page's are named set.kb.*)
	ShortcutsPage(EditorApp& app, Rid scope);
	~ShortcutsPage();
	ShortcutsPage(const ShortcutsPage&) = delete;
	ShortcutsPage& operator=(const ShortcutsPage&) = delete;

	void fill();
	void focus_search();
	// the settings closed: no capture, no recording
	void stop();
	// the window's events before anything else while keys are being captured or recorded
	// (Esc must not close the settings, a shortcut must not run): true consumes it
	static bool on_window_event(const REvent& event);
	// "Open keybindings.json": the settings close before the file opens
	std::function<void()> on_close_request;

private:
	enum class Mode { None, Capture, Record };
	enum Button { kRecord, kCancel, kBoth, kReplace, kImport, kExport, kOpen, kResetAll };
	struct Binding {
		ShortcutsPage* self;
		Button button;
	};

	Rid find(const char* name) const;
	void bind(const char* name, Button button);
	void clicked(Button button);
	bool key_event(const REvent& event);

	void start_capture(const std::string& id, int index);
	void show_captured(const std::string& combo);
	void end_capture();
	// the captured keys go to the command (`take`: the other commands that had them lose them)
	void commit(bool take);
	void set_recording(bool on);
	void save();
	void set_live(const std::string& text);

	EditorApp& app_;
	Rid scope_ = R_INVALID_ID;
	RichList list_;
	std::vector<std::unique_ptr<Binding>> bindings_;
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);

	Mode mode_ = Mode::None;
	std::string filter_;        // the search's text, lower case
	std::string record_combo_;  // Record Keys: the commands these keys run
	bool setting_text_ = false; // the search set from here: not a filter typed
	// the capture: the command, the binding replaced (-1: one more), the keys pressed, who has them
	std::string capture_id_;
	int capture_index_ = -1;
	std::string captured_;
	std::vector<std::string> conflicts_;

	static ShortcutsPage* active_; // capturing or recording
};

} // namespace ed
