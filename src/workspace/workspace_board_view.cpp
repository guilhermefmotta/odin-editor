#include "workspace/workspace_board_view.hpp"

#include "core/avatar_text.hpp"
#include "workspace/workspace_board_model.hpp"

#include <algorithm>
#include <cmath>
#include <format>

namespace ed {

namespace {

struct Rgb {
	float r = 0, g = 0, b = 0;
};

Rgb theme(RColorRole role) {
	float r = 1, g = 1, b = 1, a = 1;
	Rtheme_get_color(role, &r, &g, &b, &a);
	return { r, g, b };
}

Rgb mix(Rgb a, Rgb b, float t) { return { a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t }; }

Rgb byte_rgb(int r, int g, int b) { return { r / 255.0f, g / 255.0f, b / 255.0f }; }

// macOS' system colors, light and dark: gray, blue, orange, green, red, purple
Rgb system(int which, bool dark) {
	switch (which) {
	case 1: return dark ? byte_rgb(10, 132, 255) : byte_rgb(0, 122, 255);
	case 2: return dark ? byte_rgb(255, 159, 10) : byte_rgb(255, 149, 0);
	case 3: return dark ? byte_rgb(48, 209, 88) : byte_rgb(52, 199, 89);
	case 4: return dark ? byte_rgb(255, 69, 58) : byte_rgb(255, 59, 48);
	case 5: return dark ? byte_rgb(191, 90, 242) : byte_rgb(175, 82, 222);
	default: return dark ? byte_rgb(152, 152, 157) : byte_rgb(142, 142, 147);
	}
}

Rgb state_color(activity::State s, bool dark) {
	switch (s) {
	case activity::State::NeedsYou: return system(2, dark);
	case activity::State::Error:
	case activity::State::Stuck: return system(4, dark);
	case activity::State::Working: return system(3, dark);
	case activity::State::DoneUnread: return system(1, dark);
	case activity::State::Queued:
	case activity::State::Idle: return system(0, dark);
	}
	return system(0, dark);
}

float text_width(Rid font, float size, const std::string& text) {
	float w = 0.0f, h = 0.0f;
	Rfont_measure_text(font, size, text.c_str(), &w, &h);
	return w;
}

// the text cut with "…" to fit `width` (at a code point)
std::string fit(Rid font, float size, const std::string& text, float width) {
	if (width <= 0.0f) return {};
	if (text_width(font, size, text) <= width) return text;
	std::string cut = text;
	while (!cut.empty()) {
		cut.pop_back();
		while (!cut.empty() && (static_cast<unsigned char>(cut.back()) & 0xC0) == 0x80) cut.pop_back();
		if (!cut.empty()) cut.pop_back();
		const std::string candidate = cut + "\xE2\x80\xA6";
		if (text_width(font, size, candidate) <= width) return candidate;
	}
	return {};
}

void text(RPainter* p, Rid font, float size, float x, float y, const std::string& s, Rgb c, float a) {
	if (!s.empty()) Rdraw_text(p, font, size, x, y, s.c_str(), c.r, c.g, c.b, a);
}

// sizes from the theme's font size
struct Metrics {
	float fs = 13.0f;
	float line = 19.0f;  // a text line
	float small = 11.5f; // the second lines
	float bot_row = 22.0f;
	float pad = 10.0f;
};

Metrics metrics() {
	Metrics m;
	m.fs = std::max(11.0f, Rtheme_get_metric(R_METRIC_FONT_SIZE));
	m.line = std::round(m.fs * 1.45f);
	m.small = m.fs - 1.5f;
	m.bot_row = std::round(m.fs * 1.7f);
	return m;
}

constexpr float kMargin = 14.0f, kGap = 12.0f, kCardGap = 8.0f, kHeader = 30.0f, kStripCaption = 22.0f, kStripEmpty = 40.0f;
constexpr float kStripMax = 190.0f;

} // namespace

WorkspaceBoardView::WorkspaceBoardView() {
	widget_ = Rwidget_create(R_WIDGET_CUSTOM);
	font_ = Rfont_get_default();
	bold_ = Rfont_get_variant(font_, R_FONT_BOLD);
	Rcustom_set_paint_callback(widget_, &WorkspaceBoardView::paint, this);
	Rwidget_set_event_callback(widget_, &WorkspaceBoardView::event, this);
}

WorkspaceBoardView::~WorkspaceBoardView() = default;

void WorkspaceBoardView::set(std::vector<Card> pinned, std::array<Column, 4> columns) {
	pinned_ = std::move(pinned);
	columns_ = std::move(columns);
	Rwidget_invalidate(widget_);
}

void WorkspaceBoardView::set_empty_text(std::string text) {
	empty_text_ = std::move(text);
	Rwidget_invalidate(widget_);
}

void WorkspaceBoardView::toggle(const std::string& id) {
	if (!collapsed_.erase(id)) collapsed_.insert(id);
	Rwidget_invalidate(widget_);
}

const WorkspaceBoardView::Card* WorkspaceBoardView::find(const std::string& id) const {
	for (const Card& c : pinned_)
		if (c.id == id) return &c;
	for (const Column& col : columns_)
		for (const Card& c : col.cards)
			if (c.id == id) return &c;
	return nullptr;
}

float WorkspaceBoardView::card_height(const Card& c, float) const {
	const Metrics m = metrics();
	float h = m.pad + m.line + m.line * 0.9f + m.line * 0.9f;
	if (!c.bots.empty()) {
		h += 4.0f + m.line;
		if (!collapsed(c.id)) h += m.bot_row * static_cast<float>(c.bots.size());
	}
	return h + m.pad;
}

void WorkspaceBoardView::draw_card(RPainter* p, const Card& c, float x, float y, float w, float h, bool ghost) {
	const bool dark = Rtheme_is_dark() != 0;
	const Metrics m = metrics();
	const Rgb ink = theme(R_COLOR_TEXT), panel = theme(R_COLOR_PANEL), accent = theme(R_COLOR_ACCENT), sep = theme(R_COLOR_SEPARATOR);
	const Rgb white{ 1, 1, 1 };
	const Rgb face = dark ? mix(panel, white, 0.08f) : mix(panel, white, 0.88f);
	const bool hot = (hovered_ == c.id || hovered_.starts_with(c.id + "\n")) && !drag_active_;
	const float alpha = ghost ? 0.92f : 1.0f;
	const float radius = 9.0f;
	// a soft shadow, the card, its rim
	Rdraw_rect(p, x, y + 1.0f, w, h, radius, 0, 0, 0, dark ? 0.35f : (ghost ? 0.16f : 0.07f));
	Rdraw_rect(p, x, y, w, h, radius, face.r, face.g, face.b, alpha);
	if (hot || ghost) Rdraw_rect_outline(p, x, y, w, h, radius, 1.5f, accent.r, accent.g, accent.b, ghost ? 0.9f : 0.55f);
	else if (dark) Rdraw_rect_outline(p, x, y, w, h, radius, 1.0f, 1, 1, 1, 0.09f); // a hairline: the theme's separator is too bright on a card
	else Rdraw_rect_outline(p, x, y, w, h, radius, 1.0f, sep.r, sep.g, sep.b, 0.8f);
	if (c.active) Rdraw_rect(p, x, y + 10.0f, 3.0f, m.line, 1.5f, accent.r, accent.g, accent.b, 1.0f); // this window's

	const float left = x + m.pad + 2.0f, right = x + w - m.pad;
	float cy = y + m.pad;
	// line 1: the name, a pin, the menu's "…"
	float name_right = right - 18.0f;
	if (c.pinned) {
		const std::string pin = "\xF0\x9F\x93\x8C"; // 📌
		name_right -= 18.0f;
		text(p, font_, m.small, name_right + 2.0f, cy + 1.0f, pin, ink, 0.8f);
	}
	text(p, bold_, m.fs + 0.5f, left, cy, fit(bold_, m.fs + 0.5f, c.name, name_right - left - 4.0f), ink, alpha);
	if (!ghost) {
		const float mx = right - 16.0f;
		text(p, bold_, m.fs, mx + 2.0f, cy - 3.0f, "\xE2\x80\xA6", ink, hot ? 0.75f : 0.3f);
		hits_.push_back({ HitKind::Menu, c.id, {}, mx - 4.0f, cy - 4.0f, 24.0f, m.line + 4.0f });
	}
	cy += m.line;
	// line 2: repository and branch
	const std::string where = c.missing ? "A folder is missing" : c.where;
	const Rgb where_color = c.missing ? system(4, dark) : ink;
	text(p, font_, m.small, left, cy, fit(font_, m.small, where, right - left), where_color, c.missing ? 0.95f : 0.6f);
	cy += m.line * 0.9f;
	// line 3: last active, changes, "set by you" (a pinned card: its column)
	float lx = left;
	if (c.active) text(p, font_, m.small, lx, cy, c.when, system(1, dark), 1.0f);
	else text(p, font_, m.small, lx, cy, c.when, ink, 0.5f);
	lx += text_width(font_, m.small, c.when) + 10.0f;
	if (c.changes > 0) {
		const std::string files = std::format("+{} file{}", c.changes, c.changes == 1 ? "" : "s");
		const Rgb tone = c.unreviewed > 0 ? system(2, dark) : ink;
		text(p, font_, m.small, lx, cy, files, tone, c.unreviewed > 0 ? 1.0f : 0.5f);
		lx += text_width(font_, m.small, files) + 10.0f;
	}
	std::string tag = c.by_user ? std::string("set by you") : std::string();
	if (c.pinned) tag = c.column + (c.by_user ? " \xC2\xB7 set by you" : "");
	if (!tag.empty()) {
		const float tw = text_width(font_, m.small - 1.0f, tag) + 12.0f;
		const float tx = right - tw;
		if (tx > lx) {
			const Rgb purple = system(c.by_user ? 5 : 0, dark);
			Rdraw_rect(p, tx, cy, tw, m.line * 0.85f, m.line * 0.42f, purple.r, purple.g, purple.b, dark ? 0.24f : 0.13f);
			text(p, font_, m.small - 1.0f, tx + 6.0f, cy + 1.5f, tag, purple, 1.0f);
		}
	}
	cy += m.line * 0.9f;
	// the bots: "▾ 3 bots", then one row each
	if (!c.bots.empty()) {
		cy += 4.0f;
		if (dark) Rdraw_line(p, left, cy - 2.0f, right, cy - 2.0f, 1.0f, 1, 1, 1, 0.08f);
		else Rdraw_line(p, left, cy - 2.0f, right, cy - 2.0f, 1.0f, sep.r, sep.g, sep.b, 0.7f);
		const bool folded = collapsed(c.id);
		int working = 0, needs = 0;
		for (const Bot& b : c.bots) {
			if (b.state == activity::State::Working) ++working;
			if (b.state == activity::State::NeedsYou) ++needs;
		}
		std::string head = std::format("{} {} bot{}", folded ? "\xE2\x96\xB8" : "\xE2\x96\xBE", c.bots.size(), c.bots.size() == 1 ? "" : "s");
		text(p, font_, m.small, left, cy + 2.0f, head, ink, 0.65f);
		float hx = left + text_width(font_, m.small, head) + 8.0f;
		if (needs > 0) {
			const std::string s = std::format("\xE2\x97\x86 {} needs you", needs);
			text(p, font_, m.small, hx, cy + 2.0f, s, system(2, dark), 1.0f);
			hx += text_width(font_, m.small, s) + 8.0f;
		}
		if (working > 0) text(p, font_, m.small, hx, cy + 2.0f, std::format("\xE2\x97\x8F {} working", working), system(3, dark), 1.0f);
		if (!ghost) hits_.push_back({ HitKind::Toggle, c.id, {}, x, cy, w, m.line });
		cy += m.line;
		if (!folded) {
			for (const Bot& b : c.bots) {
				const float rh = m.bot_row, mid = cy + rh * 0.5f;
				if (!ghost && hovered_ == c.id + "\n" + b.item) {
					float r = 1, g = 1, b = 1, a = 1; // a veil: with its alpha
					Rtheme_get_color(R_COLOR_ROW_HOVERED, &r, &g, &b, &a);
					Rdraw_rect(p, x + 4.0f, cy, w - 8.0f, rh, 6.0f, r, g, b, a);
				}
				// the face: its mascot, else its initials in its color
				const float av = std::min(18.0f, rh - 4.0f);
				const float ax = left, ay = mid - av * 0.5f;
				if (b.texture != R_INVALID_ID) {
					Rdraw_image(p, b.texture, ax, ay, av, av, 1, 1, 1, alpha);
				} else {
					const uint32_t rgb = b.has_color ? b.color : avatar::color(b.name);
					Rdraw_circle(p, ax + av * 0.5f, mid, av * 0.5f, ((rgb >> 16) & 0xFF) / 255.0f, ((rgb >> 8) & 0xFF) / 255.0f, (rgb & 0xFF) / 255.0f, alpha);
					const std::string ini = avatar::initials(b.name);
					const float iw = text_width(bold_, av * 0.42f, ini);
					text(p, bold_, av * 0.42f, ax + (av - iw) * 0.5f, mid - av * 0.30f, ini, white, 1.0f);
				}
				// its status mark, then its name and task; the model and time on the right
				float bx = ax + av + 6.0f;
				const Rgb st = state_color(b.state, dark);
				const std::string glyph = wsboard::status_glyph(b.state);
				text(p, font_, m.small, bx, mid - m.small * 0.62f, glyph, st, 1.0f);
				bx += 13.0f;
				const float detail_w = b.detail.empty() ? 0.0f : std::min(text_width(font_, m.small - 1.0f, b.detail), (right - bx) * 0.28f);
				const float avail = right - bx - (detail_w > 0 ? detail_w + 8.0f : 0.0f);
				const std::string name = fit(bold_, m.small, b.name, avail * 0.5f);
				const Rgb name_color = b.has_color ? Rgb{ ((b.color >> 16) & 0xFF) / 255.0f, ((b.color >> 8) & 0xFF) / 255.0f, (b.color & 0xFF) / 255.0f } : ink;
				text(p, bold_, m.small, bx, mid - m.small * 0.62f, name, b.has_color ? mix(name_color, ink, dark ? 0.15f : 0.25f) : ink, 1.0f);
				const float nw = text_width(bold_, m.small, name) + 6.0f;
				std::string title = b.title;
				if (!b.engine.empty()) title = b.engine + " \xC2\xB7 " + title;
				text(p, font_, m.small, bx + nw, mid - m.small * 0.62f, fit(font_, m.small, title, avail - nw), ink, 0.62f);
				if (detail_w > 0) text(p, font_, m.small - 1.0f, right - detail_w, mid - (m.small - 1.0f) * 0.62f, fit(font_, m.small - 1.0f, b.detail, detail_w), ink, 0.45f);
				if (!ghost) hits_.push_back({ HitKind::Bot, c.id, b.item, x, cy, w, rh });
				cy += rh;
			}
		}
	}
}

void WorkspaceBoardView::paint(Rid, RPainter* p, float width, float height, void* user_data) {
	auto* self = static_cast<WorkspaceBoardView*>(user_data);
	const bool dark = Rtheme_is_dark() != 0;
	const Metrics m = metrics();
	const Rgb ink = theme(R_COLOR_TEXT), accent = theme(R_COLOR_ACCENT), sep = theme(R_COLOR_SEPARATOR);
	self->hits_.clear();
	self->boxes_.clear();
	self->width_ = width;
	Rdraw_push_clip_rect(p, 0, 0, width, height);

	const float inner = width - kMargin * 2.0f;
	self->col_w_ = std::max(120.0f, (inner - kGap * 3.0f) / 4.0f);
	const float card_w = self->col_w_ - 12.0f;

	// ---- the Pinned strip ----
	float y = 6.0f;
	text(p, self->bold_, m.small - 0.5f, kMargin + 2.0f, y + 3.0f, "PINNED", ink, 0.5f);
	if (!self->pinned_.empty())
		text(p, self->font_, m.small - 0.5f, kMargin + 2.0f + text_width(self->bold_, m.small - 0.5f, "PINNED") + 6.0f, y + 3.0f,
			std::to_string(self->pinned_.size()), ink, 0.4f);
	y += kStripCaption;
	float strip_h = kStripEmpty;
	std::vector<float> pinned_h;
	for (const Card& c : self->pinned_) pinned_h.push_back(self->card_height(c, card_w));
	if (!pinned_h.empty()) strip_h = std::min(kStripMax, *std::max_element(pinned_h.begin(), pinned_h.end()) + 12.0f);
	self->strip_y_ = y;
	self->strip_h_ = strip_h;
	const bool strip_target = self->drag_active_ && self->drop_column_ == -1;
	{
		const Rgb well = dark ? Rgb{ 1, 1, 1 } : Rgb{ 0, 0, 0 };
		Rdraw_rect(p, kMargin, y, inner, strip_h, 10.0f, well.r, well.g, well.b, dark ? 0.035f : 0.03f);
		if (strip_target) Rdraw_rect_outline(p, kMargin, y, inner, strip_h, 10.0f, 2.0f, accent.r, accent.g, accent.b, 0.9f);
		if (self->pinned_.empty()) {
			const std::string hint = self->drag_active_ ? "Drop here to pin it" : "Drag a card here to pin it";
			const float tw = text_width(self->font_, m.small, hint);
			text(p, self->font_, m.small, kMargin + (inner - tw) * 0.5f, y + (strip_h - m.small * 1.3f) * 0.5f, hint, ink, 0.4f);
		}
	}
	const float strip_step = self->col_w_ + kGap;
	self->strip_content_ = static_cast<float>(self->pinned_.size()) * strip_step - kGap;
	self->strip_scroll_ = std::clamp(self->strip_scroll_, 0.0f, std::max(0.0f, self->strip_content_ - inner + 12.0f));
	Rdraw_push_clip_rect(p, kMargin, y, inner, strip_h);
	for (size_t i = 0; i < self->pinned_.size(); ++i) {
		const Card& c = self->pinned_[i];
		const float cx = kMargin + 6.0f + static_cast<float>(i) * strip_step - self->strip_scroll_;
		const float ch = std::min(pinned_h[i], strip_h - 12.0f);
		if (cx > width || cx + card_w < 0) continue;
		const bool lifted = self->drag_active_ && self->press_id_ == c.id;
		const size_t before = self->hits_.size();
		self->hits_.push_back({ HitKind::Card, c.id, {}, cx, y + 6.0f, card_w, ch });
		if (lifted) Rdraw_rect(p, cx, y + 6.0f, card_w, ch, 9.0f, ink.r, ink.g, ink.b, 0.06f);
		else {
			Rdraw_push_clip_rect(p, cx - 2.0f, y + 4.0f, card_w + 4.0f, ch + 4.0f);
			self->draw_card(p, c, cx, y + 6.0f, card_w, ch, false);
			Rdraw_pop_clip_rect(p);
		}
		// hits clipped by the strip are not clickable
		for (size_t k = before; k < self->hits_.size(); ++k) {
			Hit& h = self->hits_[k];
			const float bottom = std::min(h.y + h.h, y + strip_h);
			h.h = std::max(0.0f, bottom - h.y);
		}
		self->boxes_.push_back({ c.id, -1, cx, y + 6.0f, card_w, ch });
	}
	Rdraw_pop_clip_rect(p);
	y += strip_h + 12.0f;

	// ---- the columns ----
	self->col_top_ = y;
	self->col_bottom_ = height - 8.0f;
	for (size_t ci = 0; ci < self->columns_.size(); ++ci) {
		const Column& col = self->columns_[ci];
		const float cx = kMargin + static_cast<float>(ci) * (self->col_w_ + kGap);
		self->col_x_[ci] = cx;
		const Rgb tone = system(col.tone, dark);
		// header: a dot, the title, the count
		Rdraw_circle(p, cx + 8.0f, y + kHeader * 0.5f - 1.0f, 4.5f, tone.r, tone.g, tone.b, 1.0f);
		text(p, self->bold_, m.fs, cx + 19.0f, y + (kHeader - m.fs * 1.3f) * 0.5f - 1.0f, col.title, ink, 0.9f);
		const float tw = text_width(self->bold_, m.fs, col.title);
		text(p, self->font_, m.small, cx + 19.0f + tw + 7.0f, y + (kHeader - m.small * 1.3f) * 0.5f - 1.0f, std::to_string(col.cards.size()), ink, 0.45f);
		// its well
		const float wy = y + kHeader, wh = self->col_bottom_ - wy;
		const bool target = self->drag_active_ && self->drop_column_ == static_cast<int>(ci);
		const Rgb well = dark ? Rgb{ 1, 1, 1 } : Rgb{ 0, 0, 0 };
		Rdraw_rect(p, cx, wy, self->col_w_, wh, 12.0f, well.r, well.g, well.b, dark ? 0.035f : 0.03f);
		if (target) {
			Rdraw_rect(p, cx, wy, self->col_w_, wh, 12.0f, accent.r, accent.g, accent.b, 0.07f);
			Rdraw_rect_outline(p, cx, wy, self->col_w_, wh, 12.0f, 2.0f, accent.r, accent.g, accent.b, 0.9f);
		}
		float content = 6.0f;
		std::vector<float> hs;
		for (const Card& c : col.cards) {
			hs.push_back(self->card_height(c, card_w));
			content += hs.back() + kCardGap;
		}
		self->col_content_[ci] = content;
		self->scroll_[ci] = std::clamp(self->scroll_[ci], 0.0f, std::max(0.0f, content - wh + 6.0f));
		Rdraw_push_clip_rect(p, cx, wy, self->col_w_, wh);
		float cy = wy + 6.0f - self->scroll_[ci];
		for (size_t k = 0; k < col.cards.size(); ++k) {
			const Card& c = col.cards[k];
			const float ch = hs[k];
			if (cy + ch >= wy && cy <= wy + wh) {
				const bool lifted = self->drag_active_ && self->press_id_ == c.id;
				const size_t before = self->hits_.size();
				self->hits_.push_back({ HitKind::Card, c.id, {}, cx + 6.0f, cy, card_w, ch });
				if (lifted) {
					Rdraw_rect(p, cx + 6.0f, cy, card_w, ch, 9.0f, ink.r, ink.g, ink.b, 0.06f);
					Rdraw_rect_outline(p, cx + 6.0f, cy, card_w, ch, 9.0f, 1.0f, sep.r, sep.g, sep.b, dark ? 0.3f : 0.8f);
				} else {
					self->draw_card(p, c, cx + 6.0f, cy, card_w, ch, false);
				}
				for (size_t h = before; h < self->hits_.size(); ++h) {
					Hit& hit = self->hits_[h];
					const float top = std::max(hit.y, wy), bottom = std::min(hit.y + hit.h, wy + wh);
					hit.h = std::max(0.0f, bottom - top);
					hit.y = top;
				}
			}
			self->boxes_.push_back({ c.id, static_cast<int>(ci), cx + 6.0f, cy, card_w, ch });
			cy += ch + kCardGap;
		}
		if (col.cards.empty()) {
			const std::string none = self->drag_active_ ? "Drop here" : "No workspace";
			const float nw = text_width(self->font_, m.small, none);
			text(p, self->font_, m.small, cx + (self->col_w_ - nw) * 0.5f, wy + 18.0f, none, ink, 0.35f);
		}
		Rdraw_pop_clip_rect(p);
	}
	if (!self->empty_text_.empty()) {
		const float tw = text_width(self->font_, m.fs, self->empty_text_);
		text(p, self->font_, m.fs, (width - tw) * 0.5f, self->col_top_ + kHeader + 60.0f, self->empty_text_, ink, 0.5f);
	}

	// the card being dragged, under the pointer
	if (self->drag_active_)
		if (const Card* c = self->find(self->press_id_)) {
			const float ch = std::min(self->card_height(*c, card_w), 220.0f);
			const float gx = self->drag_x_ - self->grab_dx_, gy = self->drag_y_ - self->grab_dy_;
			const size_t before = self->hits_.size();
			Rdraw_push_clip_rect(p, gx - 4.0f, gy - 4.0f, card_w + 8.0f, ch + 8.0f);
			self->draw_card(p, *c, gx, gy, card_w, ch, true);
			Rdraw_pop_clip_rect(p);
			self->hits_.resize(before);
		}
	Rdraw_pop_clip_rect(p);
}

const WorkspaceBoardView::Hit* WorkspaceBoardView::hit_at(float x, float y) const {
	// the last added wins: a card's parts were added after the card
	for (auto it = hits_.rbegin(); it != hits_.rend(); ++it)
		if (x >= it->x && x < it->x + it->w && y >= it->y && y < it->y + it->h) return &*it;
	return nullptr;
}

int WorkspaceBoardView::column_at(float x, float y) const {
	if (y >= strip_y_ && y < strip_y_ + strip_h_ && x >= kMargin && x < width_ - kMargin) return -1;
	if (y < col_top_) return -2;
	for (size_t i = 0; i < col_x_.size(); ++i)
		if (x >= col_x_[i] - kGap * 0.5f && x < col_x_[i] + col_w_ + kGap * 0.5f) return static_cast<int>(i);
	return -2;
}

void WorkspaceBoardView::finish_drag(float x, float y, bool drop) {
	const std::string id = press_id_;
	const int column = column_at(x, y);
	drag_active_ = false;
	press_id_.clear();
	drop_column_ = -2;
	Rwidget_set_cursor(widget_, R_CURSOR_ARROW);
	Rwidget_invalidate(widget_);
	if (drop && column >= -1 && on_drop) {
		auto callback = on_drop;
		callback(id, column);
	}
}

int WorkspaceBoardView::event(Rid widget, const REvent* event, void* user_data) {
	auto* self = static_cast<WorkspaceBoardView*>(user_data);
	const float x = event->local_x, y = event->local_y;
	switch (event->type) {
	case R_EVENT_MOUSE_MOVE: {
		if (!self->press_id_.empty()) {
			if (!Rwindow_is_mouse_button_down(event->window, R_MOUSE_LEFT)) {
				// released outside the board: no drop
				if (self->drag_active_) self->finish_drag(x, y, false);
				self->press_id_.clear();
				return R_FALSE;
			}
			if (!self->drag_active_ && std::hypot(x - self->press_x_, y - self->press_y_) > 5.0f) {
				self->drag_active_ = true;
				Rwidget_set_tooltip(widget, "");
			}
			if (self->drag_active_) {
				self->drag_x_ = x;
				self->drag_y_ = y;
				self->drop_column_ = self->column_at(x, y);
				Rwidget_set_cursor(widget, R_CURSOR_HAND);
				Rwidget_invalidate(widget);
				return R_TRUE;
			}
		}
		const Hit* h = self->hit_at(x, y);
		std::string hot = !h ? std::string() : h->kind == HitKind::Bot ? h->id + "\n" + h->item : h->id;
		if (hot != self->hovered_) {
			// the card stays hot while over one of its bot rows
			self->hovered_ = hot;
			Rwidget_invalidate(widget);
		}
		std::string tip;
		if (h && h->kind == HitKind::Menu) tip = "Pin, move to a column, reset to automatic";
		else if (h && h->kind == HitKind::Toggle) tip = "Show or hide its bots";
		else if (h && h->kind == HitKind::Bot) tip = "Go to this bot";
		else if (h && h->kind == HitKind::Card) tip = "Open this workspace \xC2\xB7 drag it to another column or to Pinned";
		Rwidget_set_tooltip(widget, tip.c_str());
		Rwidget_set_cursor(widget, h ? R_CURSOR_HAND : R_CURSOR_ARROW);
		return R_FALSE;
	}
	case R_EVENT_MOUSE_LEAVE:
		if (!self->hovered_.empty() && !self->drag_active_) {
			self->hovered_.clear();
			Rwidget_invalidate(widget);
		}
		return R_FALSE;
	case R_EVENT_MOUSE_DOWN: {
		const Hit* h = self->hit_at(x, y);
		if (!h) return R_FALSE;
		if (event->button == R_MOUSE_RIGHT) {
			if (self->on_menu) {
				auto callback = self->on_menu;
				callback(h->id, event->x, event->y);
			}
			return R_TRUE;
		}
		if (event->button != R_MOUSE_LEFT) return R_FALSE;
		if (h->kind == HitKind::Menu) {
			if (self->on_menu) {
				auto callback = self->on_menu;
				callback(h->id, event->x, event->y);
			}
			return R_TRUE;
		}
		if (h->kind == HitKind::Toggle) {
			self->toggle(h->id);
			return R_TRUE;
		}
		self->press_id_ = h->id;
		self->press_x_ = x;
		self->press_y_ = y;
		for (const Box& b : self->boxes_)
			if (b.id == h->id) {
				self->grab_dx_ = x - b.x;
				self->grab_dy_ = y - b.y;
			}
		return R_TRUE;
	}
	case R_EVENT_MOUSE_UP: {
		if (event->button != R_MOUSE_LEFT || self->press_id_.empty()) return R_FALSE;
		if (self->drag_active_) {
			self->finish_drag(x, y, true);
			return R_TRUE;
		}
		const std::string pressed = self->press_id_;
		self->press_id_.clear();
		const Hit* h = self->hit_at(x, y);
		if (!h || h->id != pressed) return R_TRUE;
		if (h->kind == HitKind::Bot && self->on_bot) {
			auto callback = self->on_bot;
			callback(h->item);
		} else if (h->kind == HitKind::Card && self->on_open) {
			auto callback = self->on_open;
			callback(h->id);
		}
		return R_TRUE;
	}
	case R_EVENT_MOUSE_WHEEL: {
		const int column = self->column_at(x, y);
		const float step = event->wheel_precise ? 48.0f : 40.0f;
		if (column == -1) {
			const float d = event->wheel_x != 0.0f ? event->wheel_x : event->wheel_y;
			self->strip_scroll_ -= d * step;
		} else if (column >= 0) {
			self->scroll_[static_cast<size_t>(column)] -= event->wheel_y * step;
		} else {
			return R_FALSE;
		}
		Rwidget_invalidate(widget);
		return R_TRUE;
	}
	default: return R_FALSE;
	}
}

} // namespace ed
