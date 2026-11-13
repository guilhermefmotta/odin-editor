// The Ctrl+F overlay over the panes (layout: editor_workspace_ctrl_f_find_replace_overlay):
// find / replace with case, whole word and regex toggles, "n of N", and go to line.
#pragma once

#include "app/module.hpp"
#include "core/draggable.hpp"
#include "core/raven.hpp"
#include "editor/document.hpp"

#include <Raven.h>

#include <memory>
#include <optional>
#include <regex>
#include <string>
#include <string_view>
#include <vector>

namespace ed {


struct SearchOptions {
	bool match_case = false;
	bool whole_word = false;
	bool regex = false;
};

// One query compiled once, matched line by line (no match spans a line break).
// Shared by the Ctrl+F overlay and search in files.
class Matcher {
public:
	struct Hit {
		int column = 0; // bytes
		int length = 0;
	};

	Matcher() = default;
	Matcher(std::string_view query, SearchOptions options);

	bool valid() const { return valid_; } // false: empty query or a bad regex
	bool bad_regex() const { return bad_regex_; }
	// every match of one line, left to right, not overlapping
	void find(std::string_view line, std::vector<Hit>& hits) const;
	bool contains(std::string_view line) const;
	// the replacement of one match ("$1" works in regex mode)
	std::string replacement(std::string_view matched, std::string_view replace) const;
	// the whole text with every match replaced; `count` gets the number of replacements
	std::string replace_all(std::string_view text, std::string_view replace, int& count) const;

private:
	static bool is_word(char c);
	bool word_ok(std::string_view line, size_t at, size_t length) const;

	std::string needle_; // lowercased when case-insensitive
	SearchOptions options_{};
	std::optional<std::regex> regex_;
	bool valid_ = false;
	bool bad_regex_ = false;
};

class FindWidget : public Module {
public:
	// paints every match in the current editor (no-op while closed); clears the old editor's
	void refresh_highlights();
	using Module::Module;
	void init() override;

	void show(bool replace);
	void hide();
	void show_goto_line();
	void goto_line(int line, int column); // 0-based

	void find_next() { step(+1); }
	void find_prev() { step(-1); }

private:
	struct Match {
		int line = 0, column = 0, length = 0;
	};

	SearchOptions options() const { return options_; }
	void toggle(bool SearchOptions::*flag, const char* button);
	void refresh_buttons();
	// recomputes the matches of the current document when the query or the text changed
	const std::vector<Match>& matches(Document& doc);
	void invalidate() { cached_editor_ = R_INVALID_ID; }
	void update_count(Document* doc, int index);
	void step(int direction);
	void select_match(Document& doc, const Match& match);
	int match_at_selection(Document& doc);
	void replace_one();
	void replace_all();
	void on_query_changed();
	void go();

	static void on_text_changed(Rid input, const char* text, void* user_data);
	static int on_input_event(Rid input, const REvent* event, void* user_data);

	Rid box_ = R_INVALID_ID, text_ = R_INVALID_ID, replace_ = R_INVALID_ID, replace_row_ = R_INVALID_ID;
	Rid count_ = R_INVALID_ID, goto_box_ = R_INVALID_ID, goto_line_ = R_INVALID_ID;
	std::unique_ptr<Draggable> drag_find_, drag_goto_; // moved by their frame and labels
	SearchOptions options_{};
	bool visible_ = false, goto_visible_ = false;
	std::string query_;
	Matcher matcher_;

	// the matches of one document, kept while its text and the query stay the same
	std::vector<Match> matches_;
	Rid cached_editor_ = R_INVALID_ID;
	Rid highlighted_editor_ = R_INVALID_ID;
	int cached_length_ = -1;
	size_t cached_hash_ = 0;

	TextPos origin_{}; // where the incremental search started
	Timer typing_timer_;
};

} // namespace ed
