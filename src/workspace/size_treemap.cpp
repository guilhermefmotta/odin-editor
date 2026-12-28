#include "workspace/size_treemap.hpp"

#include "workspace/workspace_sizes.hpp"

#include <algorithm>
#include <cmath>

namespace ed {

namespace {

struct Rgb {
	float r, g, b;
};

// macOS' system colors: light, dark (blue, purple, orange, green, pink, teal, indigo, brown, yellow, mint)
constexpr Rgb kLight[] = { { 0, 122, 255 }, { 175, 82, 222 }, { 255, 149, 0 }, { 52, 199, 89 }, { 255, 45, 85 },
	{ 48, 176, 199 }, { 88, 86, 214 }, { 162, 132, 94 }, { 255, 204, 0 }, { 0, 199, 190 } };
constexpr Rgb kDark[] = { { 10, 132, 255 }, { 191, 90, 242 }, { 255, 159, 10 }, { 48, 209, 88 }, { 255, 55, 95 },
	{ 64, 200, 224 }, { 94, 92, 230 }, { 172, 142, 104 }, { 255, 214, 10 }, { 99, 230, 226 } };
constexpr int kColors = static_cast<int>(std::size(kLight));

Rgb theme(RColorRole role) {
	float r = 1, g = 1, b = 1, a = 1;
	Rtheme_get_color(role, &r, &g, &b, &a);
	return { r, g, b };
}

float text_width(Rid font, float size, const std::string& text) {
	float w = 0.0f, h = 0.0f;
	Rfont_measure_text(font, size, text.c_str(), &w, &h);
	return w;
}

// the text cut with "…" to fit `width` (at a code point)
std::string fit(Rid font, float size, const std::string& text, float width) {
	if (text_width(font, size, text) <= width) return text;
	std::string cut = text;
	while (!cut.empty()) {
		cut.pop_back();
		while (!cut.empty() && (static_cast<unsigned char>(cut.back()) & 0xC0) == 0x80) cut.pop_back();
		if (!cut.empty()) cut.pop_back(); // the lead byte of the code point
		const std::string candidate = cut + "\xE2\x80\xA6";
		if (text_width(font, size, candidate) <= width) return candidate;
	}
	return {};
}

} // namespace

SizeTreemap::SizeTreemap() {
	widget_ = Rwidget_create(R_WIDGET_CUSTOM);
	font_ = Rfont_get_default();
	Rcustom_set_paint_callback(widget_, &SizeTreemap::paint, this);
	Rwidget_set_event_callback(widget_, &SizeTreemap::event, this);
}

void SizeTreemap::set_tiles(std::vector<Tile> tiles) {
	tiles_ = std::move(tiles);
	laid_w_ = laid_h_ = 0.0f; // laid again at the next paint
	hovered_ = -1;
	Rwidget_invalidate(widget_);
}

void SizeTreemap::set_selected(const std::string& key) {
	if (selected_ == key) return;
	selected_ = key;
	Rwidget_invalidate(widget_);
}

void SizeTreemap::set_empty_text(std::string text) {
	empty_text_ = std::move(text);
	Rwidget_invalidate(widget_);
}

void SizeTreemap::layout(float width, float height) {
	if (laid_w_ == width && laid_h_ == height) return;
	laid_w_ = width;
	laid_h_ = height;
	std::vector<double> weights;
	weights.reserve(tiles_.size());
	for (const Tile& t : tiles_) weights.push_back(static_cast<double>(t.bytes));
	rects_ = wsman::squarify(weights, 0.0f, 0.0f, width, height);
}

int SizeTreemap::tile_at(float x, float y) const {
	for (size_t i = 0; i < rects_.size(); ++i) {
		const wsman::Rect& r = rects_[i];
		if (x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h) return static_cast<int>(i);
	}
	return -1;
}

void SizeTreemap::paint(Rid, RPainter* painter, float width, float height, void* user_data) {
	auto* self = static_cast<SizeTreemap*>(user_data);
	self->layout(width, height);
	const bool dark = Rtheme_is_dark() != 0;
	const Rgb text = theme(R_COLOR_TEXT), panel = theme(R_COLOR_CONTROL), accent = theme(R_COLOR_FOCUS);
	const float fs = std::max(10.0f, Rtheme_get_metric(R_METRIC_FONT_SIZE) - 1.5f);
	Rdraw_push_clip_rect(painter, 0.0f, 0.0f, width, height);
	if (self->rects_.empty()) {
		Rdraw_rect(painter, 0.0f, 0.0f, width, height, 8.0f, panel.r, panel.g, panel.b, 0.6f);
		const std::string& msg = self->empty_text_;
		if (!msg.empty()) {
			const float tw = text_width(self->font_, fs, msg);
			Rdraw_text(painter, self->font_, fs, (width - tw) * 0.5f, height * 0.5f - fs * 0.7f, msg.c_str(), text.r, text.g, text.b, 0.5f);
		}
		Rdraw_pop_clip_rect(painter);
		return;
	}
	constexpr float gap = 2.0f;
	for (size_t i = 0; i < self->rects_.size(); ++i) {
		const wsman::Rect& r = self->rects_[i];
		if (r.index >= self->tiles_.size()) continue;
		const Tile& t = self->tiles_[r.index];
		const float x = r.x + gap * 0.5f, y = r.y + gap * 0.5f, w = r.w - gap, h = r.h - gap;
		if (w < 1.0f || h < 1.0f) continue;
		const int ci = ((t.color % kColors) + kColors) % kColors;
		const Rgb c = dark ? kDark[ci] : kLight[ci];
		const float cr = c.r / 255.0f, cg = c.g / 255.0f, cb = c.b / 255.0f;
		const bool hot = static_cast<int>(i) == self->hovered_;
		float alpha = t.muted ? 0.42f : 0.82f;
		if (hot) alpha = std::min(1.0f, alpha + 0.12f);
		const float radius = std::min(6.0f, std::min(w, h) * 0.25f);
		Rdraw_rect(painter, x, y, w, h, radius, cr, cg, cb, alpha);
		if (t.key == self->selected_) Rdraw_rect_outline(painter, x, y, w, h, radius, 2.0f, accent.r, accent.g, accent.b, 1.0f);
		// its name and size when they fit: white on the darker colors, near black on the light ones
		const float lum = 0.299f * cr + 0.587f * cg + 0.114f * cb;
		const bool dark_text = !t.muted ? lum > 0.62f : !dark;
		const float tr = dark_text ? 0.08f : 1.0f, ta = dark_text ? 0.85f : 0.96f;
		const float pad = 6.0f;
		if (w > 34.0f && h > fs + 8.0f) {
			const std::string name = fit(self->font_, fs, t.label, w - pad * 2.0f);
			if (!name.empty()) Rdraw_text(painter, self->font_, fs, x + pad, y + 4.0f, name.c_str(), tr, tr, tr, ta);
			if (h > fs * 2.0f + 12.0f) {
				const std::string size = fit(self->font_, fs - 1.0f, wssize::human(t.bytes), w - pad * 2.0f);
				if (!size.empty()) Rdraw_text(painter, self->font_, fs - 1.0f, x + pad, y + 4.0f + fs * 1.35f, size.c_str(), tr, tr, tr, ta * 0.78f);
			}
		}
	}
	Rdraw_pop_clip_rect(painter);
}

int SizeTreemap::event(Rid widget, const REvent* event, void* user_data) {
	auto* self = static_cast<SizeTreemap*>(user_data);
	switch (event->type) {
	case R_EVENT_MOUSE_MOVE: {
		const int at = self->tile_at(event->local_x, event->local_y);
		if (at != self->hovered_) {
			self->hovered_ = at;
			std::string tip;
			if (at >= 0 && self->rects_[static_cast<size_t>(at)].index < self->tiles_.size()) {
				const Tile& t = self->tiles_[self->rects_[static_cast<size_t>(at)].index];
				tip = t.tip.empty() ? t.label + "  \xC2\xB7  " + wssize::human(t.bytes) : t.tip;
			}
			Rwidget_set_tooltip(widget, tip.c_str());
			Rwidget_set_cursor(widget, at >= 0 && self->on_click ? R_CURSOR_HAND : R_CURSOR_ARROW);
			Rwidget_invalidate(widget);
		}
		return R_FALSE;
	}
	case R_EVENT_MOUSE_LEAVE:
		if (self->hovered_ >= 0) {
			self->hovered_ = -1;
			Rwidget_invalidate(widget);
		}
		return R_FALSE;
	case R_EVENT_MOUSE_DOWN: {
		if (event->button != R_MOUSE_LEFT) return R_FALSE;
		const int at = self->tile_at(event->local_x, event->local_y);
		if (at < 0 || !self->on_click) return R_FALSE;
		const size_t index = self->rects_[static_cast<size_t>(at)].index;
		if (index >= self->tiles_.size()) return R_FALSE;
		const std::string key = self->tiles_[index].key;
		auto callback = self->on_click;
		callback(key);
		return R_TRUE;
	}
	default: return R_FALSE;
	}
}

} // namespace ed
