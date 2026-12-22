// A read-only view of lines painted by hand (a Raven Custom widget), for diffs
// and the two sides of a merge: whole-line tints, up to two gutters of line
// numbers, a sign column, clickable action glyphs, changed-word highlights and
// row selection with the mouse and the keyboard. Only the visible rows are
// painted, so a diff of 100k lines costs the same per frame as one of 10.
#pragma once

#include "features/find_target.hpp"

#include <Raven.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace ed {

class LinePane final : public FindTarget {
public:
	// Merge*: the change blocks of a 3-way merge (conflict, modified, added, deleted); File: a file's
	// bar among stacked diffs (a review), Note: a comment under the lines it is about
	enum class Tint : uint8_t { None, Added, Removed, Hunk, Header, Ours, Theirs, Resolved, Muted, MergeConflict, MergeModified, MergeAdded, MergeDeleted, File, Note };

	struct Row {
		std::string text;            // tabs already expanded
		int old_no = 0, new_no = 0;  // 1-based line numbers; 0 leaves the gutter empty
		char sign = 0;               // '+', '-' or 0, drawn between the gutters and the text
		Tint tint = Tint::None;
		int tag = -1;                // what the row belongs to (hunk, conflict), for the owner
		std::string actions;         // up to 2 clickable glyphs at the left edge ("»×")
		int mark_from = -1, mark_to = -1; // bytes of text emphasized (the words that changed)
		uint8_t lang = 0;            // language of the text (language_id), 0: no colors
	};

	LinePane(Rid font, float font_size);
	~LinePane() override;

	// ---- find (Mod+F): the panes alive, the one with the keyboard ----
	static LinePane* focused();
	static bool alive(const LinePane* pane);
	// the first pane whose widget is inside `ancestor` (a tab's content)
	static LinePane* first_inside(Rid ancestor);
	bool inside(Rid ancestor) const;
	Rid find_id() const override { return widget_; }
	uint64_t find_version() const override { return version_; }
	int find_line_count() const override { return static_cast<int>(rows_.size()); }
	std::string_view find_line(int index) const override { return rows_[static_cast<size_t>(index)].text; }
	bool find_selection(TextRange& range) const override;
	TextPos find_cursor() const override { return { cursor_, 0 }; }
	std::string find_selected_text() const override;
	void find_select(TextPos from, TextPos to) override;
	void set_find_highlights(const std::vector<FindMatch>& matches) override;
	void find_focus() override;
	bool find_read_only() const override { return true; }
	LinePane(const LinePane&) = delete;
	LinePane& operator=(const LinePane&) = delete;

	Rid widget() const { return widget_; }
	void set_gutters(int count) { gutters_ = count; }
	// keeps room for action glyphs even while no row has one
	void set_action_column(bool on) { action_column_ = on; }
	// keep_view: the cursor and the scroll stay where they were (a refresh)
	void set_rows(std::vector<Row> rows, bool keep_view);
	const std::vector<Row>& rows() const { return rows_; }
	Row& row(int index) { return rows_[static_cast<size_t>(index)]; }
	// the same rows changed in place (tints, actions): call redraw() after
	std::vector<Row>& edit_rows() { return rows_; }
	void redraw() const;
	// a language for Row::lang (a name, another name or an extension: "TypeScript", "ts"); 0 when empty
	uint8_t language_id(const std::string& name);
	// syntax colors: on by default for rows with a language
	void set_syntax(bool on) { syntax_ = on; }

	int cursor() const { return cursor_; }
	// inclusive, ordered; from == to when one row is selected
	void selection(int& from, int& to) const;
	bool has_range() const { return anchor_ != cursor_; }
	void set_cursor(int row, bool extend = false);
	// scrolls so the row is in view; `place` 0..1 puts it at that height of the view
	void reveal(int row, float place = -1.0f);
	float top() const { return scroll_y_ / line_h_; } // first visible row, fractional
	float line_height() const { return line_h_; }
	void set_top(float row);
	std::string selected_text() const;

	// the owner sees the keys first (true: handled)
	std::function<bool(const REvent&)> on_key;
	// a glyph of `actions` was clicked: row and index of the glyph
	std::function<void(int row, int action)> on_action;
	std::function<void(int row)> on_activate; // double click, Enter
	// right click on a row (the cursor moved there unless inside the selection); window coordinates
	std::function<void(int row, float x, float y)> on_context;
	// Mod+click (row) and Mod+Enter (cursor): open the file at that line; other_pane for Mod+Enter
	std::function<void(int row, bool other_pane)> on_open;
	std::function<void()> on_cursor;
	std::function<void()> on_scroll; // the user scrolled (to move other panes along)
	std::function<void()> on_destroyed;

private:
	static void on_paint(Rid widget, RPainter* painter, float width, float height, void* user_data);
	static int on_event(Rid widget, const REvent* event, void* user_data);
	static void on_destroy(Rid widget, void* user_data);
	void paint(RPainter* painter, float width, float height);
	bool handle(const REvent& event);
	bool handle_key(const REvent& event);
	int row_at(float y) const;
	void scroll_by(float dx, float dy, bool from_user);
	void clamp_scroll();
	// the syntax runs of rows [0, upto), computed in order (comments and strings span lines)
	void ensure_spans(int upto);
	float gutter_width() const;
	float actions_width() const;
	float max_scroll_y() const;
	float max_scroll_x() const;

	Rid widget_ = R_INVALID_ID;
	Rid font_ = R_INVALID_ID;
	float font_size_ = 13.0f;
	float cell_w_ = 8.0f, line_h_ = 18.0f, text_h_ = 14.0f;
	int gutters_ = 2;
	int digits_ = 1;
	int max_cols_ = 0;
	bool any_actions_ = false, action_column_ = false;

	std::vector<Row> rows_;
	// syntax colors, computed lazily up to the last row painted: per row its runs;
	// the lexer's state per side of the diff (old: '-', new: '+' and context)
	struct Span {
		int start, end;
		RToken token;
	};
	std::vector<std::vector<Span>> spans_;
	int spans_done_ = 0;
	int state_old_ = 0, state_new_ = 0;
	uint8_t state_lang_ = 0;
	std::vector<std::string> languages_; // language_id - 1 -> name
	bool syntax_ = true;
	// find: the matches painted (sorted by row) and the current one (row -1: none)
	std::vector<FindMatch> find_matches_;
	FindMatch find_current_{ -1, 0, 0 };
	uint64_t version_ = 1; // the rows' text changed
	int cursor_ = 0, anchor_ = 0;
	float scroll_x_ = 0.0f, scroll_y_ = 0.0f;
	float width_ = 0.0f, height_ = 0.0f; // of the last paint
	bool selecting_ = false, dragging_thumb_ = false;
	float thumb_grab_ = 0.0f;
	int pending_row_ = -1; // reveal() before the first paint (the height is not known yet)
	float pending_place_ = -1.0f;
};

} // namespace ed
