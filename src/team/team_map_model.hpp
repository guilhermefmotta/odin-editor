// The Team map's layout, the pure part (no widgets): Maestro in the centre, the bots around it on rings, each
// in a cell of its own that no other one touches. Units are the map's own; the view scales and moves them.
#pragma once

#include <cstddef>
#include <vector>

namespace ed::teammap {

inline constexpr float kCellW = 142.0f, kCellH = 116.0f;     // a bot: its face, its name, its role, its engine
inline constexpr float kCentreW = 176.0f, kCentreH = 150.0f; // Maestro

struct Spot {
	float x = 0, y = 0; // the cell's centre, from Maestro's
	int ring = 0;       // 1 the nearest
};
struct Layout {
	std::vector<Spot> spots;     // one per bot, in the order given: clockwise from the top, the nearest ring first
	float width = 0, height = 0; // what they take, Maestro in the middle
};
// `aspect`: the view's width / height (the rings are as wide as the view asks for)
Layout arrange(size_t bots, float aspect);

struct Place {
	float scale = 1.0f, x = 0, y = 0; // a map point p is drawn at x + p * scale
	bool overflows = false;           // it does not fit even at the smallest scale: the view pans
};
// where the map goes in a view, `pan` clamped to what there is to see
Place fit(const Layout& map, float view_w, float view_h, float& pan_x, float& pan_y);

} // namespace ed::teammap
