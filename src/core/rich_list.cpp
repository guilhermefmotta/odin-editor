#include "core/rich_list.hpp"
#include "core/avatar.hpp"
#include "core/layout_check.hpp"

#include <algorithm>
#include <cmath>

namespace ed {

namespace {

constexpr float kCardGap = 8.0f;


struct Rgba {
	float r = 1, g = 1, b = 1, a = 1;
};

Rgba theme(RColorRole role) {
	Rgba c;
	Rtheme_get_color(role, &c.r, &c.g, &c.b, &c.a);
	return c;
}

Rgba mix(Rgba a, Rgba b, float t) { return { a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, 1.0f }; }

Rgba tone_color(RichList::Tone tone) {
	using T = RichList::Tone;
	const Rgba text = theme(R_COLOR_TEXT);
	const Rgba window = theme(R_COLOR_WINDOW);
	switch (tone) {
	case T::Text: return text;
	case T::Dim: return mix(text, window, 0.38f);
	case T::Faint: return mix(text, window, 0.58f);
	case T::Accent: return theme(R_COLOR_ACCENT);
	case T::Success: return theme(R_COLOR_SUCCESS);
	case T::SuccessDim: return mix(theme(R_COLOR_SUCCESS), window, 0.38f);
	case T::Warning: return theme(R_COLOR_WARNING);
	case T::Danger: return theme(R_COLOR_DANGER);
	case T::DangerDim: return mix(theme(R_COLOR_DANGER), window, 0.38f);
	case T::Info: return theme(R_COLOR_LINK);
	case T::OnTone: return window;
	}
	return text;
}

float measure(Rid font, float size, const std::string& text) {
	if (text.empty()) return 0.0f;
	float w = 0.0f, h = 0.0f;
	Rfont_measure_text(font, size, text.c_str(), &w, &h);
	return w;
}

// the height of a line of text in that font: ascent + descent + gap, at any scale (Segoe UI's lines
// are taller than San Francisco's: a height guessed from the size alone runs one row into the next)
float text_height(Rid font, float size) {
	float w = 0.0f, h = 0.0f;
	Rfont_measure_text(font, size, "Ag", &w, &h);
	return h > 0.0f ? h : size * 1.25f;
}

// the text cut (at a code point) with "…" to fit `width`
std::string fit(Rid font, float size, const std::string& text, float width) {
	if (width <= 0.0f) return {};
	if (measure(font, size, text) <= width) return text;
	// code point starts
	std::vector<size_t> starts;
	for (size_t i = 0; i < text.size(); ++i) {
		if ((static_cast<unsigned char>(text[i]) & 0xC0) != 0x80) starts.push_back(i);
	}
	// the most code points kept (lo) whose text + "…" fits
	size_t lo = 0, hi = starts.size();
	while (lo < hi) {
		const size_t mid = (lo + hi + 1) / 2;
		const std::string candidate = text.substr(0, mid < starts.size() ? starts[mid] : text.size()) + "\xE2\x80\xA6";
		if (measure(font, size, candidate) <= width) lo = mid;
		else hi = mid - 1;
	}
	if (lo == 0) return "\xE2\x80\xA6";
	return text.substr(0, lo < starts.size() ? starts[lo] : text.size()) + "\xE2\x80\xA6";
}

} // namespace

void RichList::draw_icon(RPainter* painter, Icon icon, float cx, float cy, float r, bool hot) {
	if (icon == Icon::None) return;
	Rgba c;
	switch (icon) {
	case Icon::Passed: c = theme(R_COLOR_SUCCESS); break;
	case Icon::Failed: c = theme(R_COLOR_DANGER); break;
	case Icon::Running: c = theme(R_COLOR_LINK); break;
	case Icon::Pending: case Icon::Warning: c = theme(R_COLOR_WARNING); break;
	case Icon::Manual: case Icon::Scheduled: c = tone_color(Tone::Dim); break;
	default: c = tone_color(Tone::Faint); break;
	}
	const float t = std::max(1.4f, r * 0.17f); // the stroke
	if (hot) Rdraw_circle(painter, cx, cy, r + 3.0f, c.r, c.g, c.b, 0.22f);
	Rdraw_circle(painter, cx, cy, r, c.r, c.g, c.b, hot ? 0.26f : 0.13f);
	Rdraw_rect_outline(painter, cx - r, cy - r, r * 2.0f, r * 2.0f, r, t, c.r, c.g, c.b, 1.0f);
	auto line = [&](float x0, float y0, float x1, float y1) { Rdraw_line(painter, cx + x0 * r, cy + y0 * r, cx + x1 * r, cy + y1 * r, t, c.r, c.g, c.b, 1.0f); };
	switch (icon) {
	case Icon::Passed:
		line(-0.40f, 0.02f, -0.12f, 0.30f);
		line(-0.12f, 0.30f, 0.42f, -0.28f);
		break;
	case Icon::Failed:
		line(-0.30f, -0.30f, 0.30f, 0.30f);
		line(-0.30f, 0.30f, 0.30f, -0.30f);
		break;
	case Icon::Running: {
		// the left half filled (GitLab's running): a fan of triangles
		const float ri = r - t * 1.6f;
		constexpr int kSteps = 10;
		for (int i = 0; i < kSteps; ++i) {
			const float a0 = 3.14159265f * (0.5f + static_cast<float>(i) / kSteps), a1 = 3.14159265f * (0.5f + static_cast<float>(i + 1) / kSteps);
			Rdraw_triangle(painter, cx, cy, cx + std::cos(a0) * ri, cy - std::sin(a0) * ri, cx + std::cos(a1) * ri, cy - std::sin(a1) * ri, c.r, c.g, c.b, 1.0f);
		}
		break;
	}
	case Icon::Pending:
		line(-0.17f, -0.28f, -0.17f, 0.28f);
		line(0.17f, -0.28f, 0.17f, 0.28f);
		break;
	case Icon::Manual: {
		// a gear: a ring and six teeth
		const float ri = r * 0.30f;
		Rdraw_rect_outline(painter, cx - ri, cy - ri, ri * 2.0f, ri * 2.0f, ri, t, c.r, c.g, c.b, 1.0f);
		for (int i = 0; i < 6; ++i) {
			const float a = 3.14159265f * static_cast<float>(i) / 3.0f;
			line(std::cos(a) * 0.36f, std::sin(a) * 0.36f, std::cos(a) * 0.56f, std::sin(a) * 0.56f);
		}
		break;
	}
	case Icon::Scheduled:
		line(0.0f, 0.0f, 0.0f, -0.36f);
		line(0.0f, 0.0f, 0.26f, 0.14f);
		break;
	case Icon::Skipped:
		line(-0.32f, -0.26f, -0.06f, 0.0f);
		line(-0.06f, 0.0f, -0.32f, 0.26f);
		line(0.04f, -0.26f, 0.30f, 0.0f);
		line(0.30f, 0.0f, 0.04f, 0.26f);
		break;
	case Icon::Canceled: line(-0.30f, 0.30f, 0.30f, -0.30f); break;
	case Icon::Warning:
		line(0.0f, -0.34f, 0.0f, 0.08f);
		Rdraw_circle(painter, cx, cy + 0.32f * r, t * 0.75f, c.r, c.g, c.b, 1.0f);
		break;
	case Icon::Created: default: break;
	}
}

RichList::RichList() {
	widget_ = Rwidget_create(R_WIDGET_CUSTOM);
	font_ = Rfont_get_default();
	Rwidget_set_focusable(widget_, R_TRUE);
	Rcustom_set_paint_callback(widget_, &RichList::paint, this);
	Rwidget_set_event_callback(widget_, &RichList::event, this);
}

// the widget belongs to the window, which outlives the list's use
RichList::~RichList() = default;

float RichList::font_size() const {
	const float s = Rtheme_get_metric(R_METRIC_FONT_SIZE);
	return s > 0.0f ? s : 13.0f;
}

float RichList::line_height() const {
	const float fs = font_size();
	// the design's 1.45 × the size, never less than the font's own line and a little air
	return std::max(std::round(fs * 1.45f), std::ceil(text_height(font_, fs)) + 2.0f);
}

void RichList::set_cards(bool on) {
	if (cards_ == on) return;
	cards_ = on;
	layout();
	Rwidget_invalidate(widget_);
}

void RichList::set_grouped(bool on) {
	if (grouped_ == on) return;
	grouped_ = on;
	layout();
	Rwidget_invalidate(widget_);
}

void RichList::layout() {
	const float fs = font_size();
	laid_font_ = fs;
	const float line = line_height();
	tops_.assign(rows_.size() + 1, 0.0f);
	float y = 0.0f;
	for (size_t i = 0; i < rows_.size(); ++i) {
		tops_[i] = y;
		if (grouped_) {
			// a caption with room above it; a row; the last row of a plate keeps a gap under it
			const bool last = i + 1 == rows_.size() || rows_[i + 1].header;
			if (rows_[i].header) y += line + (i == 0 ? 6.0f : 14.0f);
			else y += (rows_[i].line2.empty() ? line + 14.0f : line * 2.0f + 14.0f) + (last ? 4.0f : 0.0f);
			continue;
		}
		y += (rows_[i].line2.empty() ? line + 8.0f : line * 2.0f + 10.0f) + (cards_ ? kCardGap + 6.0f : 0.0f);
	}
	tops_[rows_.size()] = y;
}

void RichList::set_rows(std::vector<Row> rows) {
	const std::string keep = selected_row() ? selected_row()->key : std::string();
	const int old = selected_;
	rows_ = std::move(rows);
	layout();
	asked_more_ = false;
	selected_ = -1;
	if (!keep.empty()) {
		for (size_t i = 0; i < rows_.size(); ++i) {
			if (rows_[i].key == keep) {
				selected_ = static_cast<int>(i);
				break;
			}
		}
	}
	if (selected_ < 0 && old >= 0 && !rows_.empty() && keep.empty()) selected_ = std::min(old, static_cast<int>(rows_.size()) - 1);
	if (hovered_ >= static_cast<int>(rows_.size())) hovered_ = -1;
	clamp_scroll();
	Rwidget_invalidate(widget_);
}

const RichList::Row* RichList::selected_row() const {
	return selected_ >= 0 && selected_ < static_cast<int>(rows_.size()) ? &rows_[static_cast<size_t>(selected_)] : nullptr;
}

void RichList::select(int index, bool notify) {
	if (rows_.empty()) {
		selected_ = -1;
		return;
	}
	index = std::clamp(index, -1, static_cast<int>(rows_.size()) - 1);
	if (index != selected_) focus_action_.clear();
	selected_ = index;
	if (index >= 0) ensure_visible(index);
	Rwidget_invalidate(widget_);
	if (notify && index >= 0 && on_select) on_select(index);
}

void RichList::select_key(const std::string& key, bool notify) {
	for (size_t i = 0; i < rows_.size(); ++i) {
		if (rows_[i].key == key) {
			select(static_cast<int>(i), notify);
			return;
		}
	}
}

void RichList::scroll_to(int index) {
	if (index >= 0 && index < static_cast<int>(rows_.size())) {
		ensure_visible(index);
		Rwidget_invalidate(widget_);
	}
}

int RichList::first_visible() const { return rows_.empty() ? -1 : std::max(0, row_at(0.0f)); }

int RichList::last_visible() const {
	if (rows_.empty()) return -1;
	const int r = row_at(std::max(0.0f, view_height_ - 1.0f));
	return r < 0 ? static_cast<int>(rows_.size()) - 1 : r;
}

void RichList::set_empty_text(std::string text) {
	if (text == empty_text_) return;
	empty_text_ = std::move(text);
	Rwidget_invalidate(widget_);
}

void RichList::set_more(bool more) {
	more_ = more;
	asked_more_ = false;
	Rwidget_invalidate(widget_);
}

void RichList::focus() { Rwidget_focus(widget_); }

void RichList::set_focus_action(const std::string& action) {
	if (action == focus_action_) return;
	focus_action_ = action;
	Rwidget_invalidate(widget_);
}

bool RichList::action_rect(int row, const std::string& action, float& x, float& y, float& w, float& h) const {
	for (const Hit& hit : hits_) {
		if (hit.row != row || hit.action != action) continue;
		float wx = 0, wy = 0, ww = 0, wh = 0;
		Rwidget_get_rect(widget_, &wx, &wy, &ww, &wh);
		x = wx + hit.x0;
		y = wy + hit.y0;
		w = hit.x1 - hit.x0;
		h = hit.y1 - hit.y0;
		return true;
	}
	return false;
}

int RichList::row_at(float local_y) const {
	if (rows_.empty() || tops_.size() != rows_.size() + 1) return -1;
	const float y = local_y + scroll_;
	if (y < 0.0f || y >= tops_.back()) return -1;
	const auto it = std::upper_bound(tops_.begin(), tops_.end() - 1, y);
	return static_cast<int>(it - tops_.begin()) - 1;
}

void RichList::clamp_scroll() {
	const float total = tops_.empty() ? 0.0f : tops_.back();
	scroll_ = std::clamp(scroll_, 0.0f, std::max(0.0f, total - view_height_));
}

void RichList::ensure_visible(int index) {
	if (index < 0 || static_cast<size_t>(index) + 1 >= tops_.size()) return;
	const float top = tops_[static_cast<size_t>(index)], bottom = tops_[static_cast<size_t>(index) + 1];
	if (top < scroll_) scroll_ = top;
	else if (view_height_ > 0.0f && bottom > scroll_ + view_height_) scroll_ = bottom - view_height_;
	clamp_scroll();
}

// ---------------------------------------------------------------------------
//  Painting
// ---------------------------------------------------------------------------

void RichList::paint(Rid, RPainter* painter, float width, float height, void* user_data) {
	auto* self = static_cast<RichList*>(user_data);
	if (self->laid_font_ != self->font_size()) self->layout();
	if (height != self->view_height_) {
		self->view_height_ = height;
		self->clamp_scroll();
	}
	self->hits_.clear();
	Rdraw_push_clip_rect(painter, 0.0f, 0.0f, width, height);
	if (self->rows_.empty()) {
		const Rgba dim = tone_color(Tone::Dim);
		if (!self->empty_text_.empty()) Rdraw_text(painter, self->font_, self->font_size(), 12.0f, 10.0f, self->empty_text_.c_str(), dim.r, dim.g, dim.b, 1.0f);
	} else {
		const int first = std::max(0, self->row_at(0.0f));
		for (size_t i = static_cast<size_t>(first); i < self->rows_.size(); ++i) {
			const float y = self->tops_[i] - self->scroll_;
			if (y > height) break;
			self->paint_row(painter, i, y, width);
		}
		// a dragged row: dimmed where it was, an accent line where it would go
		if (self->dragging_ && self->drop_at_ >= 0 && self->press_row_ >= 0 && static_cast<size_t>(self->press_row_) < self->rows_.size()) {
			const Rgba a = theme(R_COLOR_ACCENT), w = theme(R_COLOR_WINDOW);
			const float py = self->tops_[static_cast<size_t>(self->press_row_)] - self->scroll_;
			const float ph = self->tops_[static_cast<size_t>(self->press_row_) + 1] - self->tops_[static_cast<size_t>(self->press_row_)];
			Rdraw_rect(painter, 4.0f, py, width - 14.0f, ph, 8.0f, w.r, w.g, w.b, 0.45f);
			const float ly = self->tops_[std::min(static_cast<size_t>(self->drop_at_), self->rows_.size())] - self->scroll_;
			Rdraw_rect(painter, 8.0f, ly - 1.5f, width - 22.0f, 3.0f, 1.5f, a.r, a.g, a.b, 1.0f);
			Rdraw_circle(painter, 9.0f, ly, 4.0f, a.r, a.g, a.b, 1.0f);
		}
		const float total = self->tops_.back();
		if (total > height) {
			const float bar = std::max(24.0f, height * height / total);
			const float y = (height - bar) * (self->scroll_ / (total - height));
			const float ink = Rtheme_is_dark() ? 1.0f : 0.0f;
			Rdraw_rect(painter, width - 4.0f, y, 3.0f, bar, 1.5f, ink, ink, ink, ink > 0.5f ? 0.18f : 0.22f);
		}
		if (self->more_ && !self->asked_more_ && self->on_more && self->scroll_ + height * 1.5f >= total) {
			self->asked_more_ = true;
			auto more = self->on_more;
			more();
		}
	}
	Rdraw_pop_clip_rect(painter);
}

void RichList::paint_grouped_row(RPainter* painter, size_t index, float y, float width) {
	const Row& row = rows_[index];
	const float line = line_height();
	const float px = 4.0f, pw = width - 14.0f; // the plate
	const float h = tops_[index + 1] - tops_[index];
	if (row.header) {
		paint_line(painter, static_cast<int>(index), row.line1, px + 12.0f, px + pw - 12.0f, y + h - line - 3.0f, line);
		return;
	}
	const bool first = index == 0 || rows_[index - 1].header;
	const bool last = index + 1 == rows_.size() || rows_[index + 1].header;
	const float ph = h - (last ? 4.0f : 0.0f);
	const float radius = 10.0f;
	const Rgba bg = theme(R_COLOR_PANEL);
	// the plate's part this row covers: rounded where the plate starts and ends (a rounded
	// rectangle taller than the row, cut to it)
	const float top = first ? y : y - radius * 2.0f;
	const float bottom = last ? y + ph : y + ph + radius * 2.0f;
	Rdraw_push_clip_rect(painter, 0.0f, y, width, ph);
	Rdraw_rect(painter, px, top, pw, bottom - top, radius, bg.r, bg.g, bg.b, 1.0f);
	const bool selected = static_cast<int>(index) == selected_;
	if (selected) {
		const Rgba s = theme(R_COLOR_SELECTION);
		Rdraw_rect(painter, px, top, pw, bottom - top, radius, s.r, s.g, s.b, std::max(0.30f, s.a));
	} else if (static_cast<int>(index) == hovered_) {
		const Rgba s = theme(R_COLOR_ROW_HOVERED);
		Rdraw_rect(painter, px, top, pw, bottom - top, radius, s.r, s.g, s.b, std::max(0.25f, s.a));
	}
	// hairlines of the text's color, faint (the theme's border is a control's, too strong on a plate)
	const Rgba hair = tone_color(Tone::Text);
	Rdraw_rect_outline(painter, px, top, pw, bottom - top, radius, 1.0f, hair.r, hair.g, hair.b, 0.12f);
	Rdraw_pop_clip_rect(painter);
	// a hairline between two rows, from the text's start (as macOS draws it)
	if (!first) Rdraw_rect(painter, px + 14.0f + row.indent, y, pw - 14.0f - row.indent, 1.0f, 0.0f, hair.r, hair.g, hair.b, 0.10f);
	const float x0 = px + 14.0f + row.indent, x1 = px + pw - 12.0f;
	if (row.line2.empty()) {
		paint_line(painter, static_cast<int>(index), row.line1, x0, x1, y + (ph - line) * 0.5f, line);
	} else {
		paint_line(painter, static_cast<int>(index), row.line1, x0, x1, y + 6.0f, line);
		paint_line(painter, static_cast<int>(index), row.line2, x0, x1, y + 6.0f + line, line);
	}
}

void RichList::paint_row(RPainter* painter, size_t index, float y, float width) {
	const Row& row = rows_[index];
	const bool selected = static_cast<int>(index) == selected_;
	if (grouped_) {
		paint_grouped_row(painter, index, y, width);
		return;
	}
	if (cards_) {
		// a card: the canvas, a hairline, the selection as an accent ring over a light tint
		const float h = tops_[index + 1] - tops_[index] - kCardGap;
		const float cx = 3.0f, cw = width - 12.0f;
		const Rgba bg = theme(R_COLOR_PANEL), border = theme(R_COLOR_BORDER);
		Rdraw_rect(painter, cx, y, cw, h, 10.0f, bg.r, bg.g, bg.b, 1.0f);
		if (selected) {
			const Rgba s = theme(R_COLOR_SELECTION), a = theme(R_COLOR_ACCENT);
			Rdraw_rect(painter, cx, y, cw, h, 10.0f, s.r, s.g, s.b, std::max(0.30f, s.a));
			Rdraw_rect_outline(painter, cx, y, cw, h, 10.0f, 1.5f, a.r, a.g, a.b, 0.85f);
		} else {
			if (static_cast<int>(index) == hovered_) {
				const Rgba s = theme(R_COLOR_ROW_HOVERED);
				Rdraw_rect(painter, cx, y, cw, h, 10.0f, s.r, s.g, s.b, std::max(0.25f, s.a));
			}
			Rdraw_rect_outline(painter, cx, y, cw, h, 10.0f, 1.0f, border.r, border.g, border.b, 1.0f);
		}
		const float line = line_height();
		const float x0 = 16.0f + row.indent, x1 = width - 22.0f;
		if (row.line2.empty()) {
			paint_line(painter, static_cast<int>(index), row.line1, x0, x1, y + 7.0f, line);
		} else {
			paint_line(painter, static_cast<int>(index), row.line1, x0, x1, y + 8.0f, line);
			paint_line(painter, static_cast<int>(index), row.line2, x0, x1, y + 9.0f + line, line);
		}
		return;
	}
	const float h = tops_[index + 1] - tops_[index];
	if (row.header) {
		const Rgba band = theme(R_COLOR_HEADER);
		Rdraw_rect(painter, 2.0f, y + 1.0f, width - 8.0f, h - 2.0f, 4.0f, band.r, band.g, band.b, 0.55f);
	}
	if (selected) {
		const Rgba s = theme(R_COLOR_SELECTION);
		Rdraw_rect(painter, 2.0f, y + 1.0f, width - 8.0f, h - 2.0f, 5.0f, s.r, s.g, s.b, std::max(0.35f, s.a));
	} else if (static_cast<int>(index) == hovered_) {
		const Rgba s = theme(R_COLOR_ROW_HOVERED);
		Rdraw_rect(painter, 2.0f, y + 1.0f, width - 8.0f, h - 2.0f, 5.0f, s.r, s.g, s.b, std::max(0.25f, s.a));
	}
	const float line = line_height();
	const float x0 = 10.0f + row.indent, x1 = width - 12.0f;
	if (row.line2.empty()) {
		paint_line(painter, static_cast<int>(index), row.line1, x0, x1, y + 4.0f, line);
	} else {
		paint_line(painter, static_cast<int>(index), row.line1, x0, x1, y + 5.0f, line);
		paint_line(painter, static_cast<int>(index), row.line2, x0, x1, y + 5.0f + line, line);
	}
	// a thin rule between two-line rows (a table)
	if (!row.line2.empty() && !selected) {
		const Rgba sep = theme(R_COLOR_SEPARATOR);
		Rdraw_rect(painter, 6.0f, y + h - 1.0f, width - 16.0f, 1.0f, 0.0f, sep.r, sep.g, sep.b, 0.5f);
	}
}

void RichList::paint_line(RPainter* painter, int row, const std::vector<Seg>& segs, float x0, float x1, float y, float line_h) {
	const float base = font_size();
	struct Placed {
		const Seg* seg;
		float size, w;
	};
	// widths: fixed, else the text's; chips and dots get their padding
	std::vector<Placed> placed;
	placed.reserve(segs.size());
	float fixed = 0.0f;
	int fills = 0;
	for (const Seg& s : segs) {
		const float size = std::max(8.0f, base + s.size);
		float w = s.width;
		if ((s.image != R_INVALID_ID || s.image_space) && w <= 0.0f) w = std::round(line_h * s.image_lines) - 2.0f;
		else if (s.icon != Icon::None && w <= 0.0f) w = size + 2.0f;
		else if (s.toggle && w <= 0.0f) w = 30.0f;
		else if (w <= 0.0f && !s.fill) {
			// key caps in the interface's font: its ⌘⇧⌥⌃ are drawn as the labels draw them
			const Rid f = s.keycap && Rtheme_get_font() != R_INVALID_ID ? Rtheme_get_font() : font_;
			w = s.dot || s.avatar ? size + 6.0f : measure(f, size, s.text);
			if (s.chip || s.keycap || !s.action.empty()) w += 14.0f;
		}
		if (s.fill) ++fills;
		else fixed += w;
		placed.push_back({ &s, size, w });
	}
	const float gap = 10.0f;
	const float gaps = segs.empty() ? 0.0f : gap * static_cast<float>(segs.size() - 1);
	const float fill_w = fills ? std::max(0.0f, (x1 - x0 - fixed - gaps) / static_cast<float>(fills)) : 0.0f;
	// left ones from the left, right ones from the right
	float lx = x0, rx = x1;
	std::vector<float> xs(placed.size(), 0.0f);
	for (size_t i = 0; i < placed.size(); ++i) {
		if (placed[i].seg->right) continue;
		if (placed[i].seg->fill) placed[i].w = fill_w;
		xs[i] = lx;
		lx += placed[i].w + gap;
	}
	for (size_t i = placed.size(); i-- > 0;) {
		if (!placed[i].seg->right) continue;
		if (placed[i].seg->fill) placed[i].w = fill_w;
		xs[i] = rx - placed[i].w;
		rx = xs[i] - gap;
	}
	const float left_end = lx - gap; // where the left ones end: a right one over them is left out
	for (size_t i = 0; i < placed.size(); ++i) {
		const Seg& s = *placed[i].seg;
		const float size = placed[i].size;
		float x = xs[i], w = placed[i].w;
		if (!s.right && x >= x1) continue;
		if (!s.right && x + w > x1) w = std::max(0.0f, x1 - x);
		if (s.right && (x < x0 || x < left_end + 4.0f)) continue;
		Rgba c = tone_color(s.tone);
		if (s.has_rgb) c = Rgba{ static_cast<float>((s.rgb >> 16) & 0xFF) / 255.0f, static_cast<float>((s.rgb >> 8) & 0xFF) / 255.0f,
						   static_cast<float>(s.rgb & 0xFF) / 255.0f, 1.0f };
		const float th = text_height(s.keycap && Rtheme_get_font() != R_INVALID_ID ? Rtheme_get_font() : font_, size);
		if (layout_check::enabled() && !s.text.empty()) layout_check::text_fits("rich_list", font_, size, line_h);
		if (s.image_space) continue;
		if (s.image != R_INVALID_ID) {
			const float side = std::min(w, std::round(line_h * s.image_lines) - 2.0f);
			Rdraw_image(painter, s.image, x + (w - side) * 0.5f, y + 1.0f, side, side, 1.0f, 1.0f, 1.0f, 1.0f);
			if (!s.tip.empty() || !s.action.empty()) hits_.push_back({ row, x, y, x + w, y + side, s.action, s.tip });
			continue;
		}
		const float ty = y + (line_h - th) * 0.5f;
		const bool focused = row == selected_ && !s.action.empty() && s.action == focus_action_;
		if (s.icon != Icon::None) {
			const float r = size * 0.5f, cx = x + w * 0.5f, cy = y + line_h * 0.5f;
			if (s.link && i > 0 && placed[i - 1].seg->icon != Icon::None) {
				const float pcx = xs[i - 1] + placed[i - 1].w * 0.5f, pr = placed[i - 1].size * 0.5f;
				const Rgba sep = tone_color(Tone::Faint);
				if (cx - r - 1.0f > pcx + pr + 1.0f) Rdraw_line(painter, pcx + pr + 1.0f, cy, cx - r - 1.0f, cy, 1.0f, sep.r, sep.g, sep.b, 0.7f);
			}
			const bool hot = !s.action.empty() && hover_action_row_ == row && hover_action_ == s.action;
			if (focused) {
				const Rgba a = theme(R_COLOR_ACCENT);
				Rdraw_rect_outline(painter, cx - r - 3.0f, cy - r - 3.0f, (r + 3.0f) * 2.0f, (r + 3.0f) * 2.0f, r + 3.0f, 1.5f, a.r, a.g, a.b, 1.0f);
			}
			draw_icon(painter, s.icon, cx, cy, r, hot);
			if (!s.action.empty() || !s.tip.empty()) hits_.push_back({ row, x - 2.0f, y, x + w + 2.0f, y + line_h, s.action, s.tip });
			continue;
		}
		if (s.toggle) {
			// a switch: the track (the accent when on, the control's color with a hairline when off), its knob
			const float tw = 28.0f, th2 = 16.0f;
			const float tx = x + (w - tw) * 0.5f, tyy = y + (line_h - th2) * 0.5f;
			const bool hot = !s.action.empty() && hover_action_row_ == row && hover_action_ == s.action;
			if (s.on) {
				const Rgba track = theme(R_COLOR_SWITCH);
				Rdraw_rect(painter, tx, tyy, tw, th2, th2 * 0.5f, track.r, track.g, track.b, 1.0f);
			} else {
				// off: a faint fill of the text's color (light and dark themes alike), the knob stands out
				const Rgba ink = tone_color(Tone::Text);
				Rdraw_rect(painter, tx, tyy, tw, th2, th2 * 0.5f, ink.r, ink.g, ink.b, hot ? 0.26f : 0.18f);
			}
			const float k = th2 - 4.0f;
			const float kx = s.on ? tx + tw - 2.0f - k : tx + 2.0f;
			Rdraw_circle(painter, kx + k * 0.5f, tyy + th2 * 0.5f + 0.5f, k * 0.5f + 0.5f, 0.0f, 0.0f, 0.0f, 0.12f);
			Rdraw_circle(painter, kx + k * 0.5f, tyy + th2 * 0.5f, k * 0.5f, 1.0f, 1.0f, 1.0f, 1.0f);
			if (focused) {
				const Rgba a = theme(R_COLOR_ACCENT);
				Rdraw_rect_outline(painter, tx - 2.0f, tyy - 2.0f, tw + 4.0f, th2 + 4.0f, th2 * 0.5f + 2.0f, 1.5f, a.r, a.g, a.b, 1.0f);
			}
			if (!s.action.empty() || !s.tip.empty()) hits_.push_back({ row, tx - 2.0f, y, tx + tw + 2.0f, y + line_h, s.action, s.tip });
			continue;
		}
		if (s.avatar) {
			const float r = size * 0.5f + 2.0f;
			const float cx = x + r, cy = y + line_h * 0.5f;
			float ar, ag, ab;
			avatar::rgb(avatar::color(s.text), ar, ag, ab);
			Rdraw_circle(painter, cx, cy, r, ar, ag, ab, 1.0f);
			const std::string ini = avatar::initials(s.text);
			const float gs = std::max(7.0f, size - 4.0f);
			const float gw = measure(font_, gs, ini);
			Rdraw_text(painter, font_, gs, cx - gw * 0.5f, cy - gs * 0.62f, ini.c_str(), 1.0f, 1.0f, 1.0f, 1.0f);
			if (!s.tip.empty()) hits_.push_back({ row, x, y, x + w, y + line_h, {}, s.tip });
			continue;
		}
		if (s.dot) {
			const float r = size * 0.5f + 1.5f;
			const float cx = x + r, cy = y + line_h * 0.5f;
			Rdraw_circle(painter, cx, cy, r, c.r, c.g, c.b, 1.0f);
			const Rgba on = tone_color(Tone::OnTone);
			const float gs = size - 2.0f;
			const float gw = measure(font_, gs, s.text);
			Rdraw_text(painter, font_, gs, cx - gw * 0.5f, cy - gs * 0.62f, s.text.c_str(), on.r, on.g, on.b, 1.0f);
			continue;
		}
		const bool button = !s.action.empty();
		if (s.keycap) {
			// a key cap: a faint fill of the text's color, a hairline, small corners
			const float ch = std::min(line_h - 2.0f, th + 6.0f);
			const float cy = y + (line_h - ch) * 0.5f;
			const bool hot = button && hover_action_row_ == row && hover_action_ == s.action;
			const Rgba ink = tone_color(Tone::Text);
			if (hot) {
				const Rgba ctl = theme(R_COLOR_CONTROL_HOVERED);
				Rdraw_rect(painter, x, cy, w, ch, 5.0f, ctl.r, ctl.g, ctl.b, 1.0f);
			} else {
				Rdraw_rect(painter, x, cy, w, ch, 5.0f, ink.r, ink.g, ink.b, 0.06f);
			}
			Rdraw_rect_outline(painter, x, cy, w, ch, 5.0f, 1.0f, ink.r, ink.g, ink.b, 0.22f);
			if (focused) {
				const Rgba a = theme(R_COLOR_ACCENT);
				Rdraw_rect_outline(painter, x - 2.0f, cy - 2.0f, w + 4.0f, ch + 4.0f, 6.0f, 1.5f, a.r, a.g, a.b, 1.0f);
			}
			if (button || !s.tip.empty()) hits_.push_back({ row, x, cy, x + w, cy + ch, s.action, s.tip });
			const Rid f = Rtheme_get_font() != R_INVALID_ID ? Rtheme_get_font() : font_;
			const std::string t = fit(f, size, s.text, w - 14.0f);
			Rdraw_text(painter, f, size, x + 7.0f, ty, t.c_str(), c.r, c.g, c.b, 1.0f);
			continue;
		}
		if (s.chip || button) {
			const float ch = std::min(line_h - 2.0f, th + 6.0f);
			const float cy = y + (line_h - ch) * 0.5f;
			const bool hot = button && hover_action_row_ == row && hover_action_ == s.action;
			if (s.chip) Rdraw_rect(painter, x, cy, w, ch, ch * 0.5f, c.r, c.g, c.b, 0.16f);
			if (button) {
				if (hot) {
					const Rgba ctl = theme(R_COLOR_CONTROL_HOVERED);
					Rdraw_rect(painter, x, cy, w, ch, 5.0f, ctl.r, ctl.g, ctl.b, 0.95f);
				} else {
					const Rgba border = theme(R_COLOR_CONTROL_BORDER);
					Rdraw_rect_outline(painter, x, cy, w, ch, 5.0f, 1.0f, border.r, border.g, border.b, 0.9f);
				}
				if (focused) {
					const Rgba a = theme(R_COLOR_ACCENT);
					Rdraw_rect_outline(painter, x - 2.0f, cy - 2.0f, w + 4.0f, ch + 4.0f, 6.0f, 1.5f, a.r, a.g, a.b, 1.0f);
				}
				hits_.push_back({ row, x, cy, x + w, cy + ch, s.action, s.tip });
			} else if (!s.tip.empty()) {
				hits_.push_back({ row, x, cy, x + w, cy + ch, {}, s.tip });
			}
			const std::string t = fit(font_, size, s.text, w - 14.0f);
			Rdraw_text(painter, font_, size, x + 7.0f, ty, t.c_str(), c.r, c.g, c.b, 1.0f);
			continue;
		}
		const std::string t = s.fill || s.width > 0.0f || s.right ? fit(font_, size, s.text, w) : s.text;
		Rdraw_text(painter, font_, size, x, ty, t.c_str(), c.r, c.g, c.b, 1.0f);
		if (!s.tip.empty()) hits_.push_back({ row, x, y, x + w, y + line_h, {}, s.tip });
		if (s.bold) Rdraw_text(painter, font_, size, x + 0.45f, ty, t.c_str(), c.r, c.g, c.b, 1.0f);
	}
}

// ---------------------------------------------------------------------------
//  Input
// ---------------------------------------------------------------------------

int RichList::event(Rid widget, const REvent* e, void* user_data) {
	auto* self = static_cast<RichList*>(user_data);
	const int count = static_cast<int>(self->rows_.size());
	// the button under the pointer (`any`: a segment with only a tooltip too)
	auto hit_at = [&](float x, float y, bool any = false) -> const Hit* {
		for (const Hit& h : self->hits_) {
			if ((any || !h.action.empty()) && x >= h.x0 && x <= h.x1 && y >= h.y0 && y <= h.y1) return &h;
		}
		return nullptr;
	};
	switch (e->type) {
	case R_EVENT_MOUSE_WHEEL:
		self->scroll_ += -e->wheel_y * (e->wheel_precise ? 48.0f : 3.0f * (self->line_height() + 8.0f));
		self->clamp_scroll();
		Rwidget_invalidate(widget);
		return R_TRUE;
	case R_EVENT_MOUSE_MOVE: {
		if (self->press_row_ >= 0) {
			if (!Rwindow_is_mouse_button_down(e->window, R_MOUSE_LEFT)) {
				// released where the list did not see it
				self->press_row_ = self->drop_at_ = -1;
				self->dragging_ = false;
				Rwidget_invalidate(widget);
			} else {
				if (!self->dragging_ && std::fabs(e->local_y - self->press_y_) > 5.0f) self->dragging_ = true;
				if (self->dragging_) {
					int at = self->row_at(e->local_y);
					if (at < 0) at = e->local_y < 0.0f ? 0 : count;
					else if (e->local_y + self->scroll_ > (self->tops_[static_cast<size_t>(at)] + self->tops_[static_cast<size_t>(at) + 1]) * 0.5f) ++at;
					if (at != self->drop_at_) {
						self->drop_at_ = at;
						Rwidget_invalidate(widget);
					}
					return R_TRUE;
				}
			}
		}
		const int row = self->row_at(e->local_y);
		const Hit* h = hit_at(e->local_x, e->local_y);
		const std::string action = h ? h->action : std::string();
		const int arow = h ? h->row : -1;
		const Hit* tipped = hit_at(e->local_x, e->local_y, true);
		const std::string tip = tipped ? tipped->tip : std::string();
		if (tip != self->tip_) {
			self->tip_ = tip;
			Rwidget_set_tooltip(widget, tip.c_str());
		}
		if (row != self->hovered_ || action != self->hover_action_ || arow != self->hover_action_row_) {
			self->hovered_ = row;
			self->hover_action_ = action;
			self->hover_action_row_ = arow;
			Rwidget_invalidate(widget);
		}
		return R_FALSE;
	}
	case R_EVENT_MOUSE_LEAVE:
		if (self->hovered_ != -1 || self->hover_action_row_ != -1) {
			self->hovered_ = -1;
			self->hover_action_row_ = -1;
			self->hover_action_.clear();
			Rwidget_invalidate(widget);
		}
		return R_FALSE;
	case R_EVENT_MOUSE_DOWN: {
		Rwidget_focus(widget);
		if (const Hit* h = hit_at(e->local_x, e->local_y); h && e->button != R_MOUSE_RIGHT) {
			const int row = h->row;
			const std::string action = h->action;
			if (row != self->selected_) self->select(row, true);
			if (self->on_action) self->on_action(row, action);
			return R_TRUE;
		}
		const int row = self->row_at(e->local_y);
		if (row < 0) return R_TRUE;
		if (row != self->selected_) self->select(row, true);
		if (e->button == R_MOUSE_LEFT && self->can_drag && self->on_reorder && self->can_drag(row)) {
			self->press_row_ = row;
			self->press_y_ = e->local_y;
			self->dragging_ = false;
			self->drop_at_ = -1;
		}
		if (e->button == R_MOUSE_LEFT && self->on_click) self->on_click(row);
		if (e->clicks >= 2 && self->on_activate) self->on_activate(row);
		return R_TRUE;
	}
	case R_EVENT_MOUSE_UP: {
		if (self->press_row_ < 0) return R_FALSE;
		const int from = self->press_row_, to = self->drop_at_;
		const bool dragged = self->dragging_;
		self->press_row_ = self->drop_at_ = -1;
		self->dragging_ = false;
		Rwidget_invalidate(widget);
		if (dragged && to >= 0 && to != from && to != from + 1 && self->on_reorder) self->on_reorder(from, to);
		return dragged ? R_TRUE : R_FALSE;
	}
	case R_EVENT_KEY_DOWN: {
		if (self->on_key && self->on_key(*e)) return R_TRUE;
		if (count == 0) return R_FALSE;
		const int page = std::max(1, static_cast<int>(self->view_height_ / (self->line_height() + 8.0f)) - 1);
		switch (e->key) {
		case R_KEY_UP: self->select(self->selected_ < 0 ? 0 : std::max(0, self->selected_ - 1), true); return R_TRUE;
		case R_KEY_DOWN: self->select(std::min(count - 1, self->selected_ + 1), true); return R_TRUE;
		case R_KEY_PAGE_UP: self->select(std::max(0, self->selected_ - page), true); return R_TRUE;
		case R_KEY_PAGE_DOWN: self->select(std::min(count - 1, self->selected_ + page), true); return R_TRUE;
		case R_KEY_HOME: self->select(0, true); return R_TRUE;
		case R_KEY_END: self->select(count - 1, true); return R_TRUE;
		case R_KEY_ENTER:
			if (self->selected_ >= 0 && self->on_activate) self->on_activate(self->selected_);
			return R_TRUE;
		default: return R_FALSE;
		}
	}
	default: return R_FALSE;
	}
}

} // namespace ed
