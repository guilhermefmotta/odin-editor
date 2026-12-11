// A list whose rows are painted by hand: colored words, pills, status dots and small buttons
// laid in columns, one or two lines a row. Virtualized (only the rows in view are drawn, a
// row's segments laid out while it paints), so a few hundred rows cost what a screen of
// them costs. Raven's ListView has one plain string a row; this is for the lists where a
// color says something (a container's health, a pipeline's status and its stages).
#pragma once

#include <Raven.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace ed {

class RichList {
public:
	// colors from the theme (success / warning / danger...), so every theme keeps them
	enum class Tone : uint8_t { Text, Dim, Faint, Accent, Success, SuccessDim, Warning, Danger, DangerDim, Info, OnTone };
	// a status icon as GitLab draws them: a ring of the status' color, its glyph inside
	enum class Icon : uint8_t { None, Passed, Failed, Running, Pending, Created, Manual, Scheduled, Skipped, Canceled, Warning };
	// paints one (the list's segments and anything else that wants the same look); `hot`: under the pointer
	static void draw_icon(RPainter* painter, Icon icon, float cx, float cy, float radius, bool hot = false);
	struct Seg {
		std::string text;
		Tone tone = Tone::Text;
		float width = 0.0f;  // a column of fixed width (0: its text's)
		bool fill = false;   // takes the width left (its text cut with "…")
		bool right = false;  // laid from the right edge, leftward
		bool chip = false;   // a pill behind it, of its tone
		bool dot = false;    // a filled circle of its tone, its text (a glyph) inside
		bool bold = false;   // drawn twice, a hair apart
		float size = 0.0f;   // a font size relative to the list's (-1: one smaller)
		std::string action;  // a click on it calls on_action (it looks like a button under the pointer)
		Icon icon = Icon::None; // a status icon (`size`: its diameter added to the font's)
		bool link = false;   // an icon joined to the icon before it by a thin line (GitLab's stages)
		std::string tip;     // its tooltip
		bool avatar = false; // the initials of `text` in a circle of its own color (core/avatar)
		bool keycap = false; // a key cap behind it (a shortcut: "⌘⇧P"), its button look when it has an action
		Rid image = R_INVALID_ID; // a picture (a teammate's mascot), square, `image_lines` lines tall from this line's top
		float image_lines = 1.0f;
		bool image_space = false; // the room of such a picture, left empty (the line under it)
		uint32_t rgb = 0;    // 0xRRGGBB: the text's own color (a teammate's) instead of its tone's; used when has_rgb
		bool has_rgb = false;
		bool toggle = false; // a switch (macOS' small one), on when `on`; its `action` toggles it
		bool on = false;
	};
	struct Row {
		std::string key; // the selection follows it across set_rows
		std::vector<Seg> line1, line2; // line2 empty: a one-line row
		float indent = 0.0f;
		bool header = false; // a group's row: a faint band behind it
	};

	RichList();
	~RichList();
	RichList(const RichList&) = delete;
	RichList& operator=(const RichList&) = delete;

	Rid widget() const { return widget_; }
	// each row a card (rounded, a hairline, a gap under it; the selection an accent ring)
	void set_cards(bool on);
	// macOS' inset grouped rows (System Settings): the rows between two headers on one rounded
	// plate, hairlines between them; a header is a small caption above its plate
	void set_grouped(bool on);

	// replaces the rows; the selection follows its key (else stays at its index)
	void set_rows(std::vector<Row> rows);
	const std::vector<Row>& rows() const { return rows_; }
	size_t size() const { return rows_.size(); }
	int selected() const { return selected_; }
	const Row* selected_row() const;
	// selects (and scrolls to) a row; `notify`: on_select is told
	void select(int index, bool notify = false);
	void select_key(const std::string& key, bool notify = false);
	void scroll_to(int index);
	// the rows on screen
	int first_visible() const;
	int last_visible() const;
	void set_empty_text(std::string text);
	// a line's height: the font's own (ascent + descent) at the current scale and a little air, at
	// least 1.45 × its size; a one-line row is that + 8
	float line_height() const;
	// more rows can come: on_more when the end comes into view (once until set_rows)
	void set_more(bool more);
	void focus();
	// a segment's action of the selected row drawn with a focus ring (the keyboard walks them); "" none
	void set_focus_action(const std::string& action);
	const std::string& focus_action() const { return focus_action_; }
	// where a row's action was painted last, in window coordinates: false when it is not on screen
	bool action_rect(int row, const std::string& action, float& x, float& y, float& w, float& h) const;

	std::function<void(int index)> on_select;   // a click, the arrows
	std::function<void(int index)> on_activate; // a double click, Enter
	std::function<void(int index)> on_click;    // a click on a row (not on one of its buttons)
	std::function<void(int index, const std::string& action)> on_action;
	std::function<void()> on_more;
	// a key the list does not use itself (Left / Right...): true when handled
	std::function<bool(const REvent& event)> on_key;
	// rows dragged to another place (agentmsg's Queue view): set can_drag to allow it (a row may
	// be picked up when it says so); on_reorder gets the row and where it was dropped: the index of
	// the row it goes before (size(): at the end). The list does not move rows itself.
	std::function<bool(int index)> can_drag;
	std::function<void(int from, int to)> on_reorder;

private:
	struct Hit {
		int row = -1;
		float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
		std::string action, tip;
	};
	static void paint(Rid widget, RPainter* painter, float width, float height, void* user_data);
	static int event(Rid widget, const REvent* event, void* user_data);
	void paint_row(RPainter* painter, size_t index, float y, float width);
	void paint_line(RPainter* painter, int row, const std::vector<Seg>& segs, float x0, float x1, float y, float line_h);
	void layout();
	int row_at(float local_y) const;
	void clamp_scroll();
	void ensure_visible(int index);
	float font_size() const;

	Rid widget_ = R_INVALID_ID;
	Rid font_ = R_INVALID_ID;
	std::vector<Row> rows_;
	std::vector<float> tops_; // each row's top; tops_.back(): the total height
	float laid_font_ = 0.0f;
	std::string empty_text_;
	std::vector<Hit> hits_; // the buttons painted last frame
	std::string hover_action_, focus_action_, tip_;
	int hover_action_row_ = -1;
	int selected_ = -1, hovered_ = -1;
	float scroll_ = 0.0f, view_height_ = 0.0f;
	bool more_ = false, asked_more_ = false;
	bool cards_ = false;
	bool grouped_ = false;
	void paint_grouped_row(RPainter* painter, size_t index, float y, float width);
	// a row being dragged (can_drag): the row pressed, where, whether it moved enough, the drop
	int press_row_ = -1, drop_at_ = -1;
	float press_y_ = 0.0f;
	bool dragging_ = false;
};

} // namespace ed
