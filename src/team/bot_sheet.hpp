// A sheet over the Team window for what moving a bot between engines asks or shows (M10): a change
// against a rule of the user's workflow (Move anyway / Cancel), the workflow file's lines to update (a
// diff: Update / Not now), skills edited since Odin published them (Overwrite / Keep), a test run's
// two reports side by side. Sections of text, read-only code (a diff, a report), an editable sample,
// two columns; a row of buttons. Esc or a click outside closes it (nothing is applied then).
#pragma once

#include <Raven.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace ed {

class EditorApp;
class ModalPanel;

class BotSheet {
public:
	BotSheet(EditorApp& app, Rid overlay);
	~BotSheet();
	BotSheet(const BotSheet&) = delete;
	BotSheet& operator=(const BotSheet&) = delete;

	struct Section {
		enum class Kind { Text, Code, Input, Columns };
		Kind kind = Kind::Text;
		std::string heading; // a small caps line over it ("" none)
		std::string text;    // Text / Code / Input: its text; Columns: the left one's
		std::string right, left_title, right_title; // Columns
		bool warn = false;   // Text: amber (a rule broken, an edited copy)
		int lines = 0;       // Code / Input / Columns: its height in lines (0: fitted, at most 16)
	};
	struct Button {
		std::string label;
		std::function<void()> action;
		bool primary = false;
		bool keep_open = false; // the action shows something else in it (a run): not closed
	};
	void show(const std::string& title, std::vector<Section> sections, std::vector<Button> buttons);
	bool is_open() const;
	void close();
	// the Input section's text now ("" none)
	std::string input() const;
	// a button by its label (tests: EDITOR_RUN "team:sheet:<label>"); false none of that label
	bool press(const std::string& label);
	// what it shows, on stderr (tests)
	void dump() const;

private:
	struct Binding {
		BotSheet* self;
		size_t index;
	};
	static void on_click(Rid button, void* user_data);
	EditorApp& app_;
	Rid overlay_;
	std::unique_ptr<ModalPanel> modal_;
	Rid root_ = R_INVALID_ID, input_ = R_INVALID_ID;
	std::string title_;
	std::vector<Section> sections_;
	std::vector<Button> buttons_;
	std::vector<std::unique_ptr<Binding>> bindings_;
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace ed
