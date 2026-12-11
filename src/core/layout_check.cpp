#include "core/layout_check.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <set>
#include <string>
#include <tuple>
#include <vector>

namespace ed::layout_check {

namespace {

bool g_enabled = false;

struct Item {
	Rid id;
	float x, y, w, h;
	std::string text;
};

const char* type_name(RWidgetType t) {
	switch (t) {
		case R_WIDGET_LABEL: return "label";
		case R_WIDGET_BUTTON: return "button";
		case R_WIDGET_CHECKBOX: return "checkbox";
		default: return "widget";
	}
}

std::string describe(const Item& it) {
	std::string path;
	// the nearest names up the tree tell where it is
	int named = 0;
	for (Rid w = it.id; w != R_INVALID_ID && named < 2; w = Rwidget_get_parent(w)) {
		const char* n = Rwidget_get_name(w);
		if (n && *n) {
			path = path.empty() ? std::string(n) : std::string(n) + "/" + path;
			++named;
		}
	}
	std::string text = it.text.size() > 40 ? it.text.substr(0, 40) + "…" : it.text;
	char box[96];
	std::snprintf(box, sizeof(box), " [%.0f,%.0f %.0fx%.0f]", it.x, it.y, it.w, it.h);
	return std::string(type_name(Rwidget_get_type(it.id))) + " \"" + text + "\" in " + (path.empty() ? "?" : path) + box;
}

bool inside(Rid w, Rid ancestor) {
	for (; w != R_INVALID_ID; w = Rwidget_get_parent(w))
		if (w == ancestor) return true;
	return false;
}

// the texts, visible and on top at their middle (not under a modal, not scrolled away)
void collect(Rid root, Rid w, float cx0, float cy0, float cx1, float cy1, std::vector<Item>& out, int& squeezed) {
	if (w == R_INVALID_ID || Rwidget_get_visibility(w) != R_VISIBLE) return;
	float x = 0, y = 0, width = 0, height = 0;
	Rwidget_get_rect(w, &x, &y, &width, &height);
	if (width <= 0.5f || height <= 0.5f) return;
	const RWidgetType type = Rwidget_get_type(w);
	const float vx0 = std::max(x, cx0), vy0 = std::max(y, cy0), vx1 = std::min(x + width, cx1), vy1 = std::min(y + height, cy1);
	if (vx1 - vx0 <= 0.5f || vy1 - vy0 <= 0.5f) return;
	if (type == R_WIDGET_LABEL || type == R_WIDGET_CHECKBOX || type == R_WIDGET_BUTTON) {
		const char* t = type == R_WIDGET_LABEL ? Rlabel_get_text(w) : type == R_WIDGET_CHECKBOX ? Rcheckbox_get_text(w) : nullptr;
		std::string text = t ? t : "";
		if (type == R_WIDGET_BUTTON) {
			const char* n = Rwidget_get_name(w);
			text = n && *n ? std::string("#") + n : "#button";
		}
		const bool has_text = type == R_WIDGET_BUTTON || !text.empty();
		// drawn outside a box that does not clip it (rows spilling over the next sidebar section)
		if (!text.empty()) {
			for (Rid a = Rwidget_get_parent(w); a != R_INVALID_ID && a != root; a = Rwidget_get_parent(a)) {
				float ax = 0, ay = 0, aw = 0, ah = 0;
				Rwidget_get_rect(a, &ax, &ay, &aw, &ah);
				if (aw <= 0.5f || ah <= 0.5f) continue;
				if (vy0 < ay - 2.0f || vy1 > ay + ah + 2.0f) {
					const Item it{ w, vx0, vy0, vx1 - vx0, vy1 - vy0, text };
					const char* an = Rwidget_get_name(a);
					std::fprintf(stderr, "[overlaps] spills: %s out of %s [%.0f,%.0f %.0fx%.0f]\n", describe(it).c_str(), an && *an ? an : "(a box)", ax, ay, aw, ah);
					++squeezed;
					break;
				}
			}
		}
		// on top where it shows (a modal over the sidebar hides what is under it)
		const Rid top = Rwidget_pick(root, (vx0 + vx1) * 0.5f, (vy0 + vy1) * 0.5f);
		if (has_text && top != R_INVALID_ID && (inside(top, w) || inside(w, top))) {
			Item it{ w, vx0, vy0, vx1 - vx0, vy1 - vy0, text };
			// less height than the text asks for: its lines run into the next row's
			float dw = 0, dh = 0;
			Rwidget_get_desired_size(w, &dw, &dh);
			if (type == R_WIDGET_LABEL && height + 1.0f < dh && vy1 - vy0 >= height - 0.5f) {
				std::fprintf(stderr, "[overlaps] squeezed: %s needs %.1f high, has %.1f\n", describe(it).c_str(), dh, height);
				++squeezed;
			}
			out.push_back(std::move(it));
		}
	}
	// what scrolls or is cut clips its children
	const bool clips = type == R_WIDGET_SCROLL_BOX || type == R_WIDGET_LIST_VIEW || type == R_WIDGET_TREE_VIEW;
	const float nx0 = clips ? vx0 : cx0, ny0 = clips ? vy0 : cy0, nx1 = clips ? vx1 : cx1, ny1 = clips ? vy1 : cy1;
	const int n = Rwidget_get_child_count(w);
	for (int i = 0; i < n; ++i) collect(root, Rwidget_get_child(w, i), nx0, ny0, nx1, ny1, out, squeezed);
}

int g_items = 0;

int check_tree(Rid root, const char* where) {
	std::vector<Item> items;
	int problems = 0;
	collect(root, root, -1e9f, -1e9f, 1e9f, 1e9f, items, problems);
	g_items += static_cast<int>(items.size());
	for (size_t i = 0; i < items.size(); ++i) {
		for (size_t j = i + 1; j < items.size(); ++j) {
			const Item& a = items[i];
			const Item& b = items[j];
			if (inside(a.id, b.id) || inside(b.id, a.id)) continue;
			const float ix = std::min(a.x + a.w, b.x + b.w) - std::max(a.x, b.x);
			const float iy = std::min(a.y + a.h, b.y + b.h) - std::max(a.y, b.y);
			// more than a pixel or two of overlap on both axes: drawn over one another
			if (ix <= 2.0f || iy <= 2.0f) continue;
			std::fprintf(stderr, "[overlaps] %s: %s  x  %s (%.0fx%.0f)\n", where, describe(a).c_str(), describe(b).c_str(), ix, iy);
			++problems;
		}
	}
	return problems;
}

} // namespace

int overlaps(Rid window) {
	g_enabled = true;
	g_items = 0;
	int problems = check_tree(Rwindow_get_content(window), "window");
	for (int i = 0, n = Rwindow_get_popup_count(window); i < n; ++i) problems += check_tree(Rwindow_get_popup(window, i), "popup");
	std::fprintf(stderr, "[overlaps] %d problem(s) in %d texts at scale %.2f\n", problems, g_items, Rwindow_get_scale(window));
	return problems;
}

bool enabled() { return g_enabled; }

void text_fits(const char* view, Rid font, float size, float line_h) {
	if (!g_enabled) return;
	static std::set<std::tuple<std::string, int, int>> told;
	float w = 0, h = 0;
	Rfont_measure_text(font, size, "Ag", &w, &h);
	if (h <= line_h + 0.5f) return;
	if (!told.emplace(view, static_cast<int>(size * 10), static_cast<int>(line_h * 10)).second) return;
	std::fprintf(stderr, "[overlaps] %s: a line %.1f high holds text %.1f high (size %.1f)\n", view, line_h, h, size);
}

} // namespace ed::layout_check
