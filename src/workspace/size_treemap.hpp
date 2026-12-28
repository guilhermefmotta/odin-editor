// A treemap of sizes painted by hand (the Workspaces table's strip, workspace/workspace_manager):
// one rounded tile per item, its area proportional to its size (wsman::squarify), its name and
// size inside when they fit, a tooltip with both. A click on a tile calls on_click with its key;
// the selected tile has an accent ring. Colors are macOS' system colors (their dark variants in a
// dark theme), so every theme keeps the Cupertino look.
#pragma once

#include "workspace/workspace_manager_model.hpp"

#include <Raven.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace ed {

class SizeTreemap {
public:
	struct Tile {
		std::string key, label;
		uint64_t bytes = 0;
		int color = 0;      // an index into the palette (a workspace's own color)
		bool muted = false; // drawn lighter (an item that is not the folder's: history, worktrees)
		std::string tip;    // its tooltip ("" label and size)
	};

	SizeTreemap();
	SizeTreemap(const SizeTreemap&) = delete;
	SizeTreemap& operator=(const SizeTreemap&) = delete;

	Rid widget() const { return widget_; }
	void set_tiles(std::vector<Tile> tiles);
	const std::vector<Tile>& tiles() const { return tiles_; }
	void set_selected(const std::string& key);
	// shown when there is no tile ("Sizing…", "Nothing sized yet")
	void set_empty_text(std::string text);
	// the tiles as laid out last (tests): the rectangles, in the widget's coordinates
	const std::vector<wsman::Rect>& rects() const { return rects_; }

	std::function<void(const std::string& key)> on_click;

private:
	static void paint(Rid widget, RPainter* painter, float width, float height, void* user_data);
	static int event(Rid widget, const REvent* event, void* user_data);
	int tile_at(float x, float y) const;
	void layout(float width, float height);

	Rid widget_ = R_INVALID_ID;
	Rid font_ = R_INVALID_ID;
	std::vector<Tile> tiles_;
	std::vector<wsman::Rect> rects_;
	float laid_w_ = 0.0f, laid_h_ = 0.0f;
	std::string selected_, empty_text_;
	int hovered_ = -1;
};

} // namespace ed
