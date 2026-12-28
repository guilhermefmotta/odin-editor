// The Workspace board's cards, painted by hand (workspace/workspace_board): the Pinned strip on top,
// then the columns Todo · In progress · In review · Done, each a stack of rounded cards that scrolls by
// itself. A card: the workspace's name, its repository and branch, when it was last active, its
// changes, "set by you" when the user put it in that column, and a collapsible list of its bots (the
// bot's face, a status mark, its name and task, the model and how long).
//
// A click on a card opens the workspace, on a bot row jumps to that bot, on "N bots" folds the list,
// on "…" (or a right click) asks for the card's menu. A card dragged to another column, or to the
// Pinned strip, is dropped there (on_drop). Colors are macOS' system colors (their dark variants in a
// dark theme) over the theme's own panel colors, so every theme keeps the Cupertino look.
#pragma once

#include "activity/activity_model.hpp"

#include <Raven.h>

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace ed {

class WorkspaceBoardView {
public:
	struct Bot {
		std::string item;           // its activity item's id
		std::string name, title;    // "Builder", "Add rate limiting"
		std::string detail;         // "opus · 4m"
		std::string engine;         // "Codex" ("" Claude Code: the default)
		activity::State state = activity::State::Idle;
		Rid texture = R_INVALID_ID; // its mascot, colored (else its initials)
		uint32_t color = 0;         // 0xRRGGBB of its name
		bool has_color = false;
	};
	struct Card {
		std::string id, name;
		std::string where;   // "api · main"
		std::string when;    // "5 min ago", "This window"
		int changes = 0, unreviewed = 0;
		bool by_user = false, pinned = false, active = false, missing = false;
		std::string column;  // its column's title (a pinned card's tag)
		std::vector<Bot> bots;
	};
	struct Column {
		std::string title;   // "In progress"
		int tone = 0;        // 0 gray, 1 blue, 2 orange, 3 green
		std::vector<Card> cards;
	};
	// a laid out card (window units relative to the view; tests, the drag)
	struct Box {
		std::string id;
		int column = -1; // -1 the Pinned strip
		float x = 0, y = 0, w = 0, h = 0;
	};

	WorkspaceBoardView();
	~WorkspaceBoardView();
	WorkspaceBoardView(const WorkspaceBoardView&) = delete;
	WorkspaceBoardView& operator=(const WorkspaceBoardView&) = delete;

	Rid widget() const { return widget_; }
	void set(std::vector<Card> pinned, std::array<Column, 4> columns);
	void set_empty_text(std::string text);
	// the cards as laid out at the last paint
	const std::vector<Box>& boxes() const { return boxes_; }
	bool collapsed(const std::string& id) const { return collapsed_.count(id) > 0; }
	void toggle(const std::string& id);
	bool dragging() const { return drag_active_; }

	std::function<void(const std::string& id)> on_open;
	std::function<void(const std::string& item)> on_bot;
	// column 0..3, or -1: the Pinned strip
	std::function<void(const std::string& id, int column)> on_drop;
	// x, y: in the window
	std::function<void(const std::string& id, float x, float y)> on_menu;

private:
	enum class HitKind { None, Card, Bot, Toggle, Menu };
	struct Hit {
		HitKind kind = HitKind::None;
		std::string id, item;
		float x = 0, y = 0, w = 0, h = 0;
	};
	static void paint(Rid widget, RPainter* painter, float width, float height, void* user_data);
	static int event(Rid widget, const REvent* event, void* user_data);
	float card_height(const Card& c, float width) const;
	void draw_card(RPainter* p, const Card& c, float x, float y, float w, float h, bool ghost);
	const Hit* hit_at(float x, float y) const;
	int column_at(float x, float y) const; // -1 the strip, -2 none
	const Card* find(const std::string& id) const;
	void finish_drag(float x, float y, bool drop);

	Rid widget_ = R_INVALID_ID, font_ = R_INVALID_ID, bold_ = R_INVALID_ID;
	std::vector<Card> pinned_;
	std::array<Column, 4> columns_;
	std::string empty_text_;
	std::set<std::string> collapsed_;
	std::array<float, 4> scroll_{};
	float strip_scroll_ = 0.0f;
	// what the last paint laid out
	std::vector<Box> boxes_;
	std::vector<Hit> hits_;
	std::array<float, 4> col_x_{}, col_content_{};
	float col_w_ = 0, col_top_ = 0, col_bottom_ = 0, strip_y_ = 0, strip_h_ = 0, strip_content_ = 0, width_ = 0;
	std::string hovered_;
	// a press on a card, a drag once it moved far enough
	std::string press_id_;
	float press_x_ = 0, press_y_ = 0, grab_dx_ = 0, grab_dy_ = 0, drag_x_ = 0, drag_y_ = 0;
	bool drag_active_ = false;
	int drop_column_ = -2;
};

} // namespace ed
