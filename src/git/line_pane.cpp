#include "git/line_pane.hpp"

#include "core/appearance.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace ed {

namespace {

#ifdef __APPLE__
constexpr Ruint kMod = R_MOD_SUPER;
#else
constexpr Ruint kMod = R_MOD_CTRL;
#endif

struct Rgba {
	float r = 0, g = 0, b = 0, a = 0;
};

// the theme's semantic colors (core/appearance), set at the start of each paint
Rgba kGreen{ 0.204f, 0.827f, 0.600f, 1.0f };
Rgba kRed{ 0.973f, 0.443f, 0.443f, 1.0f };
Rgba kCyan{ 0.220f, 0.741f, 0.973f, 1.0f };
Rgba kViolet{ 0.655f, 0.545f, 0.980f, 1.0f };
bool g_dark = true;
void use_palette() {
	const auto p = ed::appearance::palette();
	g_dark = p.dark;
	kGreen = { p.green.r, p.green.g, p.green.b, 1.0f };
	kRed = { p.red.r, p.red.g, p.red.b, 1.0f };
	kCyan = { p.accent.r, p.accent.g, p.accent.b, 1.0f };
	kViolet = { p.violet.r, p.violet.g, p.violet.b, 1.0f };
}

Rgba fade(Rgba c, float a) { return { c.r, c.g, c.b, a }; }

// how a tint looks: the row, its gutter, the emphasized words
struct TintLook {
	Rgba row, gutter, mark;
};

TintLook look_of(LinePane::Tint tint) {
	using T = LinePane::Tint;
	switch (tint) {
	case T::Added: return { fade(kGreen, 0.11f), fade(kGreen, 0.20f), fade(kGreen, 0.30f) };
	case T::Removed: return { fade(kRed, 0.12f), fade(kRed, 0.22f), fade(kRed, 0.32f) };
	case T::Hunk: return { fade(kCyan, 0.07f), fade(kCyan, 0.10f), {} };
	case T::Header: return g_dark ? TintLook{ { 1, 1, 1, 0.03f }, { 1, 1, 1, 0.03f }, {} } : TintLook{ { 0, 0, 0, 0.035f }, { 0, 0, 0, 0.035f }, {} };
	case T::Ours: return { fade(kCyan, 0.11f), fade(kCyan, 0.20f), fade(kCyan, 0.28f) };
	case T::Theirs: return { fade(kViolet, 0.12f), fade(kViolet, 0.22f), fade(kViolet, 0.30f) };
	case T::Resolved: return { fade(kGreen, 0.06f), fade(kGreen, 0.12f), {} };
	// a 3-way merge's blocks (IntelliJ's colors, our palette): the row, its gutter, its changed words
	case T::MergeConflict: return { Rgba{ 0.62f, 0.27f, 0.22f, 0.30f }, Rgba{ 0.62f, 0.27f, 0.22f, 0.40f }, Rgba{ 0.80f, 0.33f, 0.26f, 0.45f } };
	case T::MergeModified: return { Rgba{ 0.30f, 0.48f, 0.82f, 0.24f }, Rgba{ 0.30f, 0.48f, 0.82f, 0.34f }, Rgba{ 0.36f, 0.56f, 0.95f, 0.42f } };
	case T::MergeAdded: return { Rgba{ 0.30f, 0.60f, 0.35f, 0.24f }, Rgba{ 0.30f, 0.60f, 0.35f, 0.34f }, Rgba{ 0.36f, 0.72f, 0.42f, 0.42f } };
	case T::MergeDeleted: return { Rgba{ 0.55f, 0.57f, 0.62f, 0.18f }, Rgba{ 0.55f, 0.57f, 0.62f, 0.26f }, {} };
	case T::File: return g_dark ? TintLook{ { 1, 1, 1, 0.075f }, { 1, 1, 1, 0.075f }, {} } : TintLook{ { 0, 0, 0, 0.06f }, { 0, 0, 0, 0.06f }, {} };
	case T::Note: return { Rgba{ 0.98f, 0.75f, 0.14f, 0.13f }, Rgba{ 0.98f, 0.75f, 0.14f, 0.22f }, {} };
	case T::None:
	case T::Muted: break;
	}
	return {};
}

bool continuation(unsigned char c) { return (c & 0xC0) == 0x80; }

// the byte where code point `n` starts (or the size)
size_t byte_of_column(const std::string& text, int n) {
	size_t i = 0;
	for (int col = 0; i < text.size() && col < n; ++col) {
		++i;
		while (i < text.size() && continuation(static_cast<unsigned char>(text[i]))) ++i;
	}
	return i;
}

int columns_of(const std::string& text, size_t bytes) {
	int cols = 0;
	for (size_t i = 0; i < bytes && i < text.size(); ++i) {
		if (!continuation(static_cast<unsigned char>(text[i]))) ++cols;
	}
	return cols;
}

int digits_of(int n) {
	int d = 1;
	while (n >= 10) {
		n /= 10;
		++d;
	}
	return d;
}

} // namespace

namespace {
// every pane alive, for the find widget
std::vector<LinePane*>& registry() {
	static std::vector<LinePane*> panes;
	return panes;
}
} // namespace

LinePane* LinePane::focused() {
	for (LinePane* pane : registry()) {
		if (pane->widget_ != R_INVALID_ID && Rwidget_is_focused(pane->widget_)) return pane;
	}
	return nullptr;
}

bool LinePane::alive(const LinePane* pane) {
	const auto& panes = registry();
	return std::find(panes.begin(), panes.end(), pane) != panes.end() && pane->widget_ != R_INVALID_ID;
}

bool LinePane::inside(Rid ancestor) const {
	for (Rid w = widget_; w != R_INVALID_ID; w = Rwidget_get_parent(w)) {
		if (w == ancestor) return true;
	}
	return false;
}

LinePane* LinePane::first_inside(Rid ancestor) {
	for (LinePane* pane : registry()) {
		if (pane->widget_ != R_INVALID_ID && pane->inside(ancestor)) return pane;
	}
	return nullptr;
}

bool LinePane::find_selection(TextRange& range) const {
	// the match the find widget selected, while the cursor is still on its row
	if (find_current_.line < 0 || find_current_.line != cursor_) return false;
	range.from = { find_current_.line, find_current_.column };
	range.to = { find_current_.line, find_current_.column + find_current_.length };
	return true;
}

std::string LinePane::find_selected_text() const {
	TextRange range;
	if (!find_selection(range) || static_cast<size_t>(range.from.line) >= rows_.size()) return {};
	return rows_[static_cast<size_t>(range.from.line)].text.substr(static_cast<size_t>(range.from.column),
		static_cast<size_t>(range.to.column - range.from.column));
}

void LinePane::find_select(TextPos from, TextPos to) {
	find_current_ = { from.line, from.column, to.column - from.column };
	set_cursor(from.line);
	reveal(from.line, 0.35f);
	// the match in view horizontally too
	const float x = static_cast<float>(from.column) * cell_w_;
	if (width_ > 0.0f && (x < scroll_x_ || x > scroll_x_ + width_ * 0.7f)) {
		scroll_x_ = std::max(0.0f, x - width_ * 0.3f);
		clamp_scroll();
	}
	redraw();
}

void LinePane::set_find_highlights(const std::vector<FindMatch>& matches) {
	find_matches_ = matches;
	if (matches.empty()) find_current_ = { -1, 0, 0 };
	redraw();
}

void LinePane::find_focus() {
	if (widget_ != R_INVALID_ID) Rwidget_focus(widget_);
}

LinePane::LinePane(Rid font, float font_size) : font_(font), font_size_(font_size) {
	registry().push_back(this);
	widget_ = Rwidget_create(R_WIDGET_CUSTOM);
	Rwidget_set_accessible_role(widget_, R_ROLE_DOCUMENT);
	Rwidget_set_accessible_name(widget_, "Diff lines");
	Rwidget_set_focusable(widget_, R_TRUE);
	Rcustom_set_paint_callback(widget_, &LinePane::on_paint, this);
	Rwidget_set_event_callback(widget_, &LinePane::on_event, this);
	Rwidget_set_destroy_callback(widget_, &LinePane::on_destroy, this);
	float w = 0.0f, h = 0.0f;
	Rfont_measure_text(font_, font_size_, "MMMMMMMMMM", &w, &h);
	cell_w_ = w > 0.0f ? w / 10.0f : font_size_ * 0.6f;
	text_h_ = h > 0.0f ? h : font_size_ * 1.2f;
	line_h_ = std::ceil(std::max(text_h_, font_size_ * 1.25f) + 3.0f);
}

LinePane::~LinePane() {
	std::erase(registry(), this);
	// the widget may outlive the pane: it must not call back into it (after
	// Rshutdown there is nothing left to tell)
	if (widget_ != R_INVALID_ID && Ris_initialized() && Rwidget_is_valid(widget_)) {
		Rcustom_set_paint_callback(widget_, nullptr, nullptr);
		Rwidget_set_event_callback(widget_, nullptr, nullptr);
		Rwidget_set_destroy_callback(widget_, nullptr, nullptr);
	}
}

void LinePane::on_destroy(Rid, void* user_data) {
	auto* self = static_cast<LinePane*>(user_data);
	self->widget_ = R_INVALID_ID;
	if (self->on_destroyed) self->on_destroyed();
}

void LinePane::redraw() const {
	if (widget_ != R_INVALID_ID) Rwidget_invalidate(widget_);
}

uint8_t LinePane::language_id(const std::string& name) {
	if (name.empty()) return 0;
	for (size_t i = 0; i < languages_.size(); ++i) {
		if (languages_[i] == name) return static_cast<uint8_t>(i + 1);
	}
	if (languages_.size() >= 250) return 0;
	languages_.push_back(name);
	return static_cast<uint8_t>(languages_.size());
}

void LinePane::ensure_spans(int upto) {
	upto = std::min(upto, static_cast<int>(rows_.size()));
	if (spans_.size() != rows_.size()) spans_.resize(rows_.size());
	RTokenSpan buffer[256];
	for (; spans_done_ < upto; ++spans_done_) {
		const Row& row = rows_[static_cast<size_t>(spans_done_)];
		std::vector<Span>& out = spans_[static_cast<size_t>(spans_done_)];
		out.clear();
		// a hunk or a file starts again: comments / strings of the lines before do not go on
		if (row.lang == 0 || row.tint == Tint::Hunk || row.tint == Tint::Header || row.tint == Tint::File || row.tint == Tint::Note || row.lang != state_lang_) {
			state_old_ = state_new_ = 0;
			state_lang_ = row.lang;
		}
		if (row.lang == 0 || row.tint == Tint::Hunk || row.tint == Tint::Header || row.tint == Tint::Muted) continue;
		const char* language = languages_[static_cast<size_t>(row.lang - 1)].c_str();
		const int length = static_cast<int>(row.text.size());
		int count = 0;
		if (row.sign == '-') {
			state_old_ = Rsyntax_tokenize_line(language, row.text.data(), length, state_old_, buffer, 256, &count);
		} else {
			const int before_old = state_old_;
			state_new_ = Rsyntax_tokenize_line(language, row.text.data(), length, state_new_, buffer, 256, &count);
			// context lines are on both sides: the old side goes on through them too
			if (row.sign != '+') state_old_ = Rsyntax_tokenize_line(language, row.text.data(), length, before_old, nullptr, 0, nullptr);
		}
		out.reserve(static_cast<size_t>(count));
		for (int i = 0; i < count; ++i) out.push_back({ buffer[i].start, buffer[i].end, buffer[i].token });
	}
}

void LinePane::set_rows(std::vector<Row> rows, bool keep_view) {
	rows_ = std::move(rows);
	++version_;
	find_matches_.clear();
	find_current_ = { -1, 0, 0 };
	spans_.clear();
	spans_done_ = 0;
	state_old_ = state_new_ = 0;
	state_lang_ = 0;
	int biggest = 1;
	max_cols_ = 0;
	any_actions_ = false;
	for (const Row& r : rows_) {
		biggest = std::max({ biggest, r.old_no, r.new_no });
		max_cols_ = std::max(max_cols_, columns_of(r.text, r.text.size()));
		any_actions_ = any_actions_ || !r.actions.empty();
	}
	digits_ = digits_of(biggest);
	const int last = std::max(0, static_cast<int>(rows_.size()) - 1);
	if (keep_view) {
		cursor_ = std::min(cursor_, last);
		anchor_ = std::min(anchor_, last);
	} else {
		cursor_ = anchor_ = 0;
		scroll_x_ = scroll_y_ = 0.0f;
	}
	clamp_scroll();
	redraw();
}

void LinePane::selection(int& from, int& to) const {
	from = std::min(anchor_, cursor_);
	to = std::max(anchor_, cursor_);
}

void LinePane::set_cursor(int row, bool extend) {
	if (rows_.empty()) return;
	cursor_ = std::clamp(row, 0, static_cast<int>(rows_.size()) - 1);
	if (!extend) anchor_ = cursor_;
	reveal(cursor_);
	if (on_cursor) on_cursor();
	redraw();
}

void LinePane::reveal(int row, float place) {
	if (height_ <= 0.0f) {
		pending_row_ = row;
		pending_place_ = place;
		return;
	}
	const float y = static_cast<float>(row) * line_h_;
	if (place >= 0.0f) scroll_y_ = y - place * height_;
	else if (y < scroll_y_) scroll_y_ = y;
	else if (y + line_h_ > scroll_y_ + height_) scroll_y_ = y + line_h_ - height_;
	clamp_scroll();
	redraw();
}

void LinePane::set_top(float row) {
	scroll_y_ = row * line_h_;
	clamp_scroll();
	redraw();
}

std::string LinePane::selected_text() const {
	int from = 0, to = 0;
	selection(from, to);
	std::string out;
	for (int r = from; r <= to && r < static_cast<int>(rows_.size()); ++r) {
		out += rows_[static_cast<size_t>(r)].text;
		out += '\n';
	}
	return out;
}

float LinePane::gutter_width() const {
	if (gutters_ <= 0) return 0.0f;
	return static_cast<float>(gutters_) * (static_cast<float>(digits_) * cell_w_ + 12.0f);
}

float LinePane::actions_width() const { return any_actions_ || action_column_ ? cell_w_ * 3.4f + 6.0f : 0.0f; }

float LinePane::max_scroll_y() const { return std::max(0.0f, static_cast<float>(rows_.size()) * line_h_ - height_ + line_h_ * 0.5f); }

float LinePane::max_scroll_x() const {
	const float text_w = width_ - actions_width() - gutter_width() - cell_w_ * 2.0f - 12.0f;
	return std::max(0.0f, static_cast<float>(max_cols_) * cell_w_ - text_w + cell_w_ * 2.0f);
}

void LinePane::clamp_scroll() {
	if (height_ <= 0.0f) return;
	scroll_y_ = std::clamp(scroll_y_, 0.0f, max_scroll_y());
	scroll_x_ = std::clamp(scroll_x_, 0.0f, max_scroll_x());
}

int LinePane::row_at(float y) const {
	const int row = static_cast<int>(std::floor((y + scroll_y_) / line_h_));
	return std::clamp(row, 0, std::max(0, static_cast<int>(rows_.size()) - 1));
}

void LinePane::scroll_by(float dx, float dy, bool from_user) {
	const float x = scroll_x_, y = scroll_y_;
	scroll_x_ += dx;
	scroll_y_ += dy;
	clamp_scroll();
	if (x == scroll_x_ && y == scroll_y_) return;
	redraw();
	if (from_user && on_scroll) on_scroll();
}

// ---------------------------------------------------------------------------
//  Painting
// ---------------------------------------------------------------------------

void LinePane::on_paint(Rid, RPainter* painter, float width, float height, void* user_data) {
	static_cast<LinePane*>(user_data)->paint(painter, width, height);
}

void LinePane::paint(RPainter* painter, float width, float height) {
	use_palette();
	width_ = width;
	height_ = height;
	if (pending_row_ >= 0) {
		const int row = pending_row_;
		pending_row_ = -1;
		reveal(row, pending_place_);
	}
	clamp_scroll();

	Rgba text, dim, bg, select_color, accent;
	Rwidget_get_color(widget_, R_COLOR_TEXT, &text.r, &text.g, &text.b, &text.a);
	Rwidget_get_color(widget_, R_COLOR_TEXT_PLACEHOLDER, &dim.r, &dim.g, &dim.b, &dim.a);
	Rwidget_get_color(widget_, R_COLOR_INPUT, &bg.r, &bg.g, &bg.b, &bg.a);
	Rwidget_get_color(widget_, R_COLOR_SELECTION, &select_color.r, &select_color.g, &select_color.b, &select_color.a);
	Rwidget_get_color(widget_, R_COLOR_ACCENT, &accent.r, &accent.g, &accent.b, &accent.a);
	auto rect = [&](float x, float y, float w, float h, Rgba c) {
		if (c.a > 0.0f) Rdraw_rect(painter, x, y, w, h, 0.0f, c.r, c.g, c.b, c.a);
	};
	auto draw_text = [&](float x, float y, const char* s, Rgba c) { Rdraw_text(painter, font_, font_size_, x, y, s, c.r, c.g, c.b, c.a); };

	rect(0, 0, width, height, bg);
	if (rows_.empty()) return;

	const bool focused = Rwidget_is_focused(widget_) != 0;
	const float aw = actions_width(), gw = gutter_width();
	const float sign_x = aw + gw + 4.0f;
	const float text_x = sign_x + cell_w_ * 1.6f;
	const float text_dy = std::floor((line_h_ - text_h_) * 0.5f);
	const float gutter_w = static_cast<float>(digits_) * cell_w_ + 12.0f;
	int sel_from = 0, sel_to = 0;
	selection(sel_from, sel_to);
	const bool range = sel_from != sel_to;

	const int first = static_cast<int>(scroll_y_ / line_h_);
	const int last = std::min(static_cast<int>(rows_.size()), static_cast<int>((scroll_y_ + height) / line_h_) + 1);
	const int first_col = static_cast<int>(scroll_x_ / cell_w_);
	const int visible_cols = static_cast<int>((width - text_x) / cell_w_) + 3;
	char number[16];

	if (syntax_) ensure_spans(last);
	for (int r = first; r < last; ++r) {
		const Row& row = rows_[static_cast<size_t>(r)];
		const float y = static_cast<float>(r) * line_h_ - scroll_y_;
		const TintLook look = look_of(row.tint);
		rect(0, y, width, line_h_, look.row);
		if (gw > 0.0f) rect(aw, y, gw, line_h_, look.gutter);
		if (r >= sel_from && r <= sel_to && (range || focused)) rect(0, y, width, line_h_, fade(select_color, range ? select_color.a * 0.85f : select_color.a * 0.45f));
		if (r == cursor_ && focused) rect(0, y, 2.0f, line_h_, accent);

		// action glyphs
		if (!row.actions.empty()) {
			size_t i = 0;
			for (int k = 0; i < row.actions.size() && k < 2; ++k) {
				size_t j = i + 1;
				while (j < row.actions.size() && continuation(static_cast<unsigned char>(row.actions[j]))) ++j;
				const std::string glyph = row.actions.substr(i, j - i);
				draw_text(6.0f + static_cast<float>(k) * cell_w_ * 1.7f, y + text_dy, glyph.c_str(), k == 0 ? accent : dim);
				i = j;
			}
		}
		// line numbers
		auto gutter = [&](int column, int value) {
			if (value <= 0) return;
			const int n = std::snprintf(number, sizeof(number), "%d", value);
			const float right = aw + gutter_w * static_cast<float>(column + 1) - 6.0f;
			draw_text(right - static_cast<float>(n) * cell_w_, y + text_dy, number, r == cursor_ ? text : dim);
		};
		if (gutters_ >= 2) {
			gutter(0, row.old_no);
			gutter(1, row.new_no);
		} else if (gutters_ == 1) {
			gutter(0, row.new_no ? row.new_no : row.old_no);
		}
		if (row.sign) {
			const char sign[2] = { row.sign, 0 };
			draw_text(sign_x, y + text_dy, sign, row.sign == '+' ? kGreen : row.sign == '-' ? kRed : dim);
		}

		// text: only the columns in view (minified files have very long lines)
		if (row.text.empty()) continue;
		Rdraw_push_clip_rect(painter, text_x - 1.0f, y, std::max(0.0f, width - text_x - 10.0f), line_h_);
		// find matches: amber, the current one stronger
		if (!find_matches_.empty()) {
			auto it = std::lower_bound(find_matches_.begin(), find_matches_.end(), r, [](const FindMatch& m, int row_index) { return m.line < row_index; });
			for (; it != find_matches_.end() && it->line == r; ++it) {
				const size_t a = static_cast<size_t>(it->column), b = static_cast<size_t>(it->column + it->length);
				const float x0 = text_x + static_cast<float>(columns_of(row.text, a)) * cell_w_ - scroll_x_;
				const float x1 = text_x + static_cast<float>(columns_of(row.text, b)) * cell_w_ - scroll_x_;
				const bool current = it->line == find_current_.line && it->column == find_current_.column;
				Rdraw_rect(painter, x0, y + 1.0f, std::max(2.0f, x1 - x0), line_h_ - 2.0f, 2.0f, 0.98f, 0.75f, 0.14f, current ? 0.55f : 0.26f);
			}
		}
		if (row.mark_from >= 0 && row.mark_to > row.mark_from && look.mark.a > 0.0f) {
			const float x0 = text_x + static_cast<float>(columns_of(row.text, static_cast<size_t>(row.mark_from))) * cell_w_ - scroll_x_;
			const float x1 = text_x + static_cast<float>(columns_of(row.text, static_cast<size_t>(row.mark_to))) * cell_w_ - scroll_x_;
			Rdraw_rect(painter, x0, y + 1.0f, x1 - x0, line_h_ - 2.0f, 2.0f, look.mark.r, look.mark.g, look.mark.b, look.mark.a);
		}
		const size_t from = byte_of_column(row.text, first_col);
		if (from < row.text.size()) {
			const size_t to = from + byte_of_column(row.text.substr(from), visible_cols);
			Rgba color = text;
			if (row.tint == Tint::Hunk) color = kCyan;
			else if (row.tint == Tint::Header || row.tint == Tint::Muted) color = dim;
			const std::vector<Span>* spans =
				syntax_ && static_cast<size_t>(r) < spans_.size() && !spans_[static_cast<size_t>(r)].empty() ? &spans_[static_cast<size_t>(r)] : nullptr;
			if (!spans) {
				const std::string part = row.text.substr(from, to - from);
				draw_text(text_x + static_cast<float>(first_col) * cell_w_ - scroll_x_, y + text_dy, part.c_str(), color);
			} else {
				// the visible bytes in runs: plain text in the text color, tokens in theirs
				auto piece = [&](size_t a, size_t b, Rgba c) {
					a = std::max(a, from);
					b = std::min(b, to);
					if (b <= a) return;
					const std::string part = row.text.substr(a, b - a);
					draw_text(text_x + static_cast<float>(columns_of(row.text, a)) * cell_w_ - scroll_x_, y + text_dy, part.c_str(), c);
				};
				size_t at = from;
				for (const Span& span : *spans) {
					const size_t s0 = static_cast<size_t>(std::max(0, span.start)), s1 = static_cast<size_t>(std::max(span.start, span.end));
					if (s1 <= at) continue;
					if (s0 >= to) break;
					piece(at, s0, color);
					Rgba c = color;
					Rtheme_get_token_color(span.token, &c.r, &c.g, &c.b, &c.a);
					if (c.a <= 0.0f) c = color; // the theme leaves this kind to the text color
					piece(std::max(at, s0), s1, c);
					at = std::max(at, s1);
				}
				piece(at, to, color);
			}
		}
		Rdraw_pop_clip_rect(painter);
	}

	// scroll bar
	const float max_y = max_scroll_y();
	if (max_y > 0.0f) {
		const float content = static_cast<float>(rows_.size()) * line_h_ + line_h_ * 0.5f;
		const float thumb_h = std::max(24.0f, height * height / content);
		const float thumb_y = scroll_y_ / max_y * (height - thumb_h);
		const float a = dragging_thumb_ ? 0.45f : 0.22f;
		Rdraw_rect(painter, width - 8.0f, thumb_y + 2.0f, 5.0f, thumb_h - 4.0f, 2.5f, text.r, text.g, text.b, a);
	}
}

// ---------------------------------------------------------------------------
//  Input
// ---------------------------------------------------------------------------

int LinePane::on_event(Rid, const REvent* event, void* user_data) {
	return static_cast<LinePane*>(user_data)->handle(*event) ? R_TRUE : R_FALSE;
}

bool LinePane::handle(const REvent& event) {
	switch (event.type) {
	case R_EVENT_MOUSE_DOWN: {
		if (event.button == R_MOUSE_RIGHT && !rows_.empty() && on_context) {
			Rwidget_focus(widget_);
			const int row = row_at(event.local_y);
			int from = 0, to = 0;
			selection(from, to);
			if (row < from || row > to) set_cursor(row);
			on_context(row, event.x, event.y);
			return true;
		}
		if (event.button != R_MOUSE_LEFT) return false;
		Rwidget_focus(widget_);
		const float max_y = max_scroll_y();
		if (max_y > 0.0f && event.local_x >= width_ - 11.0f) {
			const float content = static_cast<float>(rows_.size()) * line_h_ + line_h_ * 0.5f;
			const float thumb_h = std::max(24.0f, height_ * height_ / content);
			const float thumb_y = scroll_y_ / max_y * (height_ - thumb_h);
			dragging_thumb_ = true;
			thumb_grab_ = event.local_y >= thumb_y && event.local_y <= thumb_y + thumb_h ? event.local_y - thumb_y : thumb_h * 0.5f;
			scroll_by(0.0f, (event.local_y - thumb_grab_) / std::max(1.0f, height_ - thumb_h) * max_y - scroll_y_, true);
			return true;
		}
		if (rows_.empty()) return true;
		const int row = row_at(event.local_y);
		if ((any_actions_ || action_column_) && event.local_x < actions_width()) {
			const int index = static_cast<int>((event.local_x - 3.0f) / (cell_w_ * 1.7f));
			const Row& r = rows_[static_cast<size_t>(row)];
			int glyphs = 0;
			for (char c : r.actions) glyphs += continuation(static_cast<unsigned char>(c)) ? 0 : 1;
			if (index >= 0 && index < glyphs) {
				if (on_action) on_action(row, index);
				return true;
			}
		}
		if (event.clicks >= 2) {
			if (on_activate) on_activate(row);
			return true;
		}
#ifdef __APPLE__
		constexpr Ruint kOpenMod = R_MOD_SUPER;
#else
		constexpr Ruint kOpenMod = R_MOD_CTRL;
#endif
		if ((event.modifiers & kOpenMod) && on_open) {
			set_cursor(row);
			on_open(row, false);
			return true;
		}
		set_cursor(row, (event.modifiers & R_MOD_SHIFT) != 0);
		selecting_ = true;
		return true;
	}
	case R_EVENT_MOUSE_MOVE:
		if (dragging_thumb_) {
			const float content = static_cast<float>(rows_.size()) * line_h_ + line_h_ * 0.5f;
			const float thumb_h = std::max(24.0f, height_ * height_ / content);
			scroll_by(0.0f, (event.local_y - thumb_grab_) / std::max(1.0f, height_ - thumb_h) * max_scroll_y() - scroll_y_, true);
			return true;
		}
		if (selecting_) {
			if (event.local_y < 0.0f) scroll_by(0.0f, -line_h_, true);
			else if (event.local_y > height_) scroll_by(0.0f, line_h_, true);
			set_cursor(row_at(std::clamp(event.local_y, 0.0f, height_ - 1.0f)), true);
			return true;
		}
		return false;
	case R_EVENT_MOUSE_UP:
		if (!selecting_ && !dragging_thumb_) return false;
		selecting_ = false;
		dragging_thumb_ = false;
		redraw();
		return true;
	case R_EVENT_MOUSE_WHEEL: {
		const float unit = event.wheel_precise ? 48.0f : line_h_ * 3.0f;
		float dx = -event.wheel_x * unit, dy = -event.wheel_y * unit;
		if (event.modifiers & R_MOD_SHIFT) std::swap(dx, dy);
		// one axis at a time: a trackpad swipe is never straight, and the text would wobble
		if (std::fabs(dx) > std::fabs(dy)) dy = 0.0f;
		else dx = 0.0f;
		scroll_by(dx, dy, true);
		return true;
	}
	case R_EVENT_KEY_DOWN: return handle_key(event);
	default: return false;
	}
}

bool LinePane::handle_key(const REvent& event) {
	if (on_key && on_key(event)) return true;
	const bool shift = (event.modifiers & R_MOD_SHIFT) != 0;
	const bool mod = (event.modifiers & kMod) != 0;
	const int page = std::max(1, static_cast<int>(height_ / line_h_) - 1);
	switch (event.key) {
	case R_KEY_UP: set_cursor(cursor_ - 1, shift); return true;
	case R_KEY_DOWN: set_cursor(cursor_ + 1, shift); return true;
	case R_KEY_PAGE_UP: set_cursor(cursor_ - page, shift); return true;
	case R_KEY_PAGE_DOWN: set_cursor(cursor_ + page, shift); return true;
	case R_KEY_HOME: set_cursor(0, shift); return true;
	case R_KEY_END: set_cursor(static_cast<int>(rows_.size()) - 1, shift); return true;
	case R_KEY_LEFT: scroll_by(-cell_w_ * 4.0f, 0.0f, true); return true;
	case R_KEY_RIGHT: scroll_by(cell_w_ * 4.0f, 0.0f, true); return true;
	case R_KEY_ENTER:
		if (mod && on_open && !rows_.empty()) {
			on_open(cursor_, true);
			return true;
		}
		if (on_activate && !rows_.empty()) on_activate(cursor_);
		return true;
	case R_KEY_C:
		if (!mod) return false;
		Rclipboard_set_text(selected_text().c_str());
		return true;
	case R_KEY_A:
		if (!mod || rows_.empty()) return false;
		anchor_ = 0;
		cursor_ = static_cast<int>(rows_.size()) - 1;
		if (on_cursor) on_cursor();
		redraw();
		return true;
	default: return false;
	}
}

} // namespace ed
