#include "terminal/terminal_view.hpp"

#include "core/raven.hpp"

#include <algorithm>
#include <cmath>

namespace ed {

namespace {

#ifdef __APPLE__
constexpr Ruint kCopyPasteMod = R_MOD_SUPER; // Cmd+C / Cmd+V
#else
constexpr Ruint kCopyPasteMod = R_MOD_CTRL | R_MOD_SHIFT; // Ctrl+Shift+C / V, Ctrl+C stays ^C
#endif

void to_rgb(float r, float g, float b, uint8_t out[3]) {
	out[0] = static_cast<uint8_t>(std::clamp(r, 0.0f, 1.0f) * 255.0f + 0.5f);
	out[1] = static_cast<uint8_t>(std::clamp(g, 0.0f, 1.0f) * 255.0f + 0.5f);
	out[2] = static_cast<uint8_t>(std::clamp(b, 0.0f, 1.0f) * 255.0f + 0.5f);
}

void append_utf8(std::string& out, char32_t c) {
	if (c < 0x80) out += static_cast<char>(c);
	else if (c < 0x800) {
		out += static_cast<char>(0xC0 | (c >> 6));
		out += static_cast<char>(0x80 | (c & 0x3F));
	} else if (c < 0x10000) {
		out += static_cast<char>(0xE0 | (c >> 12));
		out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
		out += static_cast<char>(0x80 | (c & 0x3F));
	} else {
		out += static_cast<char>(0xF0 | (c >> 18));
		out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
		out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
		out += static_cast<char>(0x80 | (c & 0x3F));
	}
}

} // namespace

TerminalView::TerminalView(Rid font, float font_size) : font_(font), font_size_(font_size) {
	widget_ = Rwidget_create(R_WIDGET_CUSTOM);
	Rwidget_set_focusable(widget_, R_TRUE);
	Rwidget_set_cursor(widget_, R_CURSOR_IBEAM);
	Rcustom_set_paint_callback(widget_, &TerminalView::on_paint, this);
	Rwidget_set_event_callback(widget_, &TerminalView::on_event, this);
	Rwidget_set_destroy_callback(widget_, &TerminalView::on_destroy, this);
	float w = 0.0f, h = 0.0f;
	Rfont_measure_text(font_, font_size_, "MMMMMMMMMM", &w, &h);
	cell_w_ = w > 0.0f ? w / 10.0f : font_size_ * 0.6f;
	cell_h_ = std::ceil(std::max(h, font_size_ * 1.25f));
	terminal_ = std::make_unique<Terminal>(24, 80);
}

TerminalView::~TerminalView() {
	// the widget may outlive the view at shutdown: it must not call back into it
	if (widget_ != R_INVALID_ID && Rwidget_is_valid(widget_)) {
		Rcustom_set_paint_callback(widget_, nullptr, nullptr);
		Rwidget_set_event_callback(widget_, nullptr, nullptr);
		Rwidget_set_destroy_callback(widget_, nullptr, nullptr);
	}
}

bool TerminalView::start(std::vector<std::string> argv, const fs::path& cwd, const std::vector<std::string>& env) {
	listen();
	return terminal_->start(std::move(argv), cwd, env);
}

bool TerminalView::start_with(const std::function<std::unique_ptr<Pty>(int rows, int cols)>& make) {
	listen();
	return terminal_->start_with(make);
}

void TerminalView::listen() {
	// output arrives on the reader thread: one hand-off to the UI thread at a time
	std::weak_ptr<TerminalView> weak = weak_from_this();
	terminal_->set_on_output([this, weak] {
		if (post_pending_.exchange(true)) return;
		post_ui([weak] {
			if (auto self = weak.lock()) self->output_arrived();
		});
	});
}

void TerminalView::output_arrived() {
	post_pending_ = false;
	// one snapshot per hand-off (coalesced output), not one per frame
	terminal_->snapshot(grid_, scroll_);
	scroll_ = grid_.scroll;
	grid_stale_ = false;
	request_redraw();
	if (grid_.exited != last_exited_ || grid_.title != last_title_) {
		last_exited_ = grid_.exited;
		last_title_ = grid_.title;
		if (on_change_) on_change_();
	}
}

void TerminalView::request_redraw() const {
	if (const Rid window = Rwidget_get_window(widget_); window != R_INVALID_ID) Rwindow_request_redraw(window);
}

// ---------------------------------------------------------------------------
//  Drawing
// ---------------------------------------------------------------------------

void TerminalView::on_paint(Rid, RPainter* painter, float width, float height, void* user_data) {
	static_cast<TerminalView*>(user_data)->paint(painter, width, height);
}

bool TerminalView::selected(int row, int col) const {
	if (!has_selection_) return false;
	int r0 = sel_row0_, c0 = sel_col0_, r1 = sel_row1_, c1 = sel_col1_;
	if (r1 < r0 || (r1 == r0 && c1 < c0)) {
		std::swap(r0, r1);
		std::swap(c0, c1);
	}
	if (row < r0 || row > r1) return false;
	if (row == r0 && col < c0) return false;
	if (row == r1 && col >= c1) return false;
	return true;
}

void TerminalView::paint(RPainter* painter, float width, float height) {
	// the grid follows the size of the widget
	const int cols = std::max(2, static_cast<int>((width - 2 * kPadding) / cell_w_));
	const int rows = std::max(1, static_cast<int>((height - 2 * kPadding) / cell_h_));
	if (rows != terminal_->rows() || cols != terminal_->cols()) {
		terminal_->resize(rows, cols);
		grid_stale_ = true;
	}

	float tr, tg, tb, ta, ar, ag, ab, aa, pr, pg, pb, pa;
	Rwidget_get_color(widget_, R_COLOR_TEXT, &tr, &tg, &tb, &ta);
	Rwidget_get_color(widget_, R_COLOR_ACCENT, &ar, &ag, &ab, &aa);
	Rwidget_get_color(widget_, R_COLOR_WINDOW, &pr, &pg, &pb, &pa);
	{
		uint8_t fg[3], bg[3];
		to_rgb(tr, tg, tb, fg);
		to_rgb(pr, pg, pb, bg);
		if (!colors_set_ || !std::equal(fg, fg + 3, default_fg_) || !std::equal(bg, bg + 3, default_bg_)) {
			colors_set_ = true;
			std::copy(fg, fg + 3, default_fg_);
			std::copy(bg, bg + 3, default_bg_);
			terminal_->set_default_colors(fg, bg);
			grid_stale_ = true;
		}
	}
	if (grid_stale_ || terminal_->dirty()) {
		terminal_->snapshot(grid_, scroll_);
		scroll_ = grid_.scroll;
		grid_stale_ = false;
	}

	Rdraw_push_clip_rect(painter, 0, 0, width, height);
	const bool focused = Rwidget_is_focused(widget_) != 0;
	const Rid bold = Rfont_get_variant(font_, R_FONT_BOLD);
	std::string run;
	for (int r = 0; r < grid_.rows; ++r) {
		const float y = kPadding + static_cast<float>(r) * cell_h_;
		// backgrounds: runs of the same color (the default one is the panel itself)
		for (int c = 0; c < grid_.cols;) {
			const TermCell& cell = grid_.at(r, c);
			const bool sel = selected(r, c);
			const bool has_bg = !cell.default_bg || cell.reverse || sel;
			if (!has_bg) {
				++c;
				continue;
			}
			int end = c + 1;
			while (end < grid_.cols) {
				const TermCell& n = grid_.at(r, end);
				if (selected(r, end) != sel || n.reverse != cell.reverse || n.default_bg != cell.default_bg ||
					!std::equal(n.bg, n.bg + 3, cell.bg) || (cell.reverse && !std::equal(n.fg, n.fg + 3, cell.fg))) break;
				++end;
			}
			const float x = kPadding + static_cast<float>(c) * cell_w_;
			const float w = static_cast<float>(end - c) * cell_w_;
			if (sel) Rdraw_rect(painter, x, y, w, cell_h_, 0, ar, ag, ab, 0.30f);
			else {
				const uint8_t* rgb = cell.reverse ? cell.fg : cell.bg;
				Rdraw_rect(painter, x, y, w, cell_h_, 0, rgb[0] / 255.0f, rgb[1] / 255.0f, rgb[2] / 255.0f, 1.0f);
			}
			c = end;
		}
		// text: runs of one color and weight; a wide glyph is its own run
		const float text_y = y + (cell_h_ - font_size_ * 1.2f) * 0.5f;
		for (int c = 0; c < grid_.cols;) {
			const TermCell& cell = grid_.at(r, c);
			if (cell.ch == 0 || cell.ch == U' ' || cell.width == 0) {
				++c;
				continue;
			}
			run.clear();
			int end = c;
			while (end < grid_.cols) {
				const TermCell& n = grid_.at(r, end);
				if (n.width == 0) {
					++end;
					continue;
				}
				if (n.bold != cell.bold || n.reverse != cell.reverse || n.default_fg != cell.default_fg ||
					!std::equal(n.fg, n.fg + 3, cell.fg) || (cell.reverse && !std::equal(n.bg, n.bg + 3, cell.bg))) break;
				if (n.width == 2 && end != c) break;
				append_utf8(run, n.ch ? n.ch : U' ');
				++end;
				if (n.width == 2) {
					++end;
					break;
				}
			}
			float fr, fg, fb;
			if (cell.reverse) {
				fr = cell.default_bg ? pr : cell.bg[0] / 255.0f;
				fg = cell.default_bg ? pg : cell.bg[1] / 255.0f;
				fb = cell.default_bg ? pb : cell.bg[2] / 255.0f;
			} else if (cell.default_fg) {
				fr = tr;
				fg = tg;
				fb = tb;
			} else {
				fr = cell.fg[0] / 255.0f;
				fg = cell.fg[1] / 255.0f;
				fb = cell.fg[2] / 255.0f;
			}
			const float x = kPadding + static_cast<float>(c) * cell_w_;
			Rdraw_text(painter, cell.bold && bold != R_INVALID_ID ? bold : font_, font_size_, x, text_y, run.c_str(), fr, fg, fb, 1.0f);
			if (cell.underline || cell.strike) {
				const float w = static_cast<float>(end - c) * cell_w_;
				const float ly = cell.underline ? y + cell_h_ - 2.0f : y + cell_h_ * 0.5f;
				Rdraw_line(painter, x, ly, x + w, ly, 1.0f, fr, fg, fb, 1.0f);
			}
			c = end;
		}
	}
	// cursor: a block when focused, an outline otherwise
	if (grid_.cursor_visible && grid_.cursor_row >= 0 && grid_.cursor_row < grid_.rows) {
		const float x = kPadding + static_cast<float>(grid_.cursor_col) * cell_w_;
		const float y = kPadding + static_cast<float>(grid_.cursor_row) * cell_h_;
		if (focused) Rdraw_rect(painter, x, y, cell_w_, cell_h_, 1.0f, ar, ag, ab, 0.75f);
		else Rdraw_rect_outline(painter, x, y, cell_w_, cell_h_, 1.0f, 1.0f, ar, ag, ab, 0.8f);
	}
	// scrolled back: a thin bar shows where
	if (grid_.scroll > 0 && grid_.scrollback > 0) {
		const float total = static_cast<float>(grid_.scrollback + grid_.rows);
		const float h = std::max(16.0f, height * static_cast<float>(grid_.rows) / total);
		const float y = (height - h) * (1.0f - static_cast<float>(grid_.scroll) / static_cast<float>(grid_.scrollback));
		Rdraw_rect(painter, width - 5.0f, y, 3.0f, h, 1.5f, tr, tg, tb, 0.35f);
	}
	if (grid_.exited) {
		Rdraw_text(painter, R_INVALID_ID, 11.0f, kPadding, height - 18.0f, "[process exited]", tr, tg, tb, 0.5f);
	}
	Rdraw_pop_clip_rect(painter);
}

// ---------------------------------------------------------------------------
//  Input
// ---------------------------------------------------------------------------

int TerminalView::on_event(Rid, const REvent* event, void* user_data) {
	return static_cast<TerminalView*>(user_data)->handle(*event) ? R_TRUE : R_FALSE;
}

void TerminalView::on_destroy(Rid, void* user_data) {
	auto* self = static_cast<TerminalView*>(user_data);
	self->widget_ = R_INVALID_ID;
	if (self->on_destroyed_) {
		// the owner releases the view: not from inside its own callback
		auto callback = self->on_destroyed_;
		post_ui(std::move(callback));
	}
}

void TerminalView::cell_at(float x, float y, int& row, int& col) const {
	col = std::clamp(static_cast<int>((x - kPadding) / cell_w_ + 0.5f), 0, std::max(grid_.cols, 1));
	row = std::clamp(static_cast<int>((y - kPadding) / cell_h_), 0, std::max(grid_.rows - 1, 0));
}

bool TerminalView::handle(const REvent& event) {
	switch (event.type) {
	case R_EVENT_MOUSE_DOWN:
		Rwidget_focus(widget_);
		if (event.button == R_MOUSE_LEFT) {
			cell_at(event.local_x, event.local_y, sel_row0_, sel_col0_);
			sel_row1_ = sel_row0_;
			sel_col1_ = sel_col0_;
			selecting_ = true;
			has_selection_ = false;
			if (event.clicks == 2) {
				// a word
				const auto word = [&](int c) {
					const char32_t ch = grid_.at(sel_row0_, std::min(c, grid_.cols - 1)).ch;
					return ch && ch != U' ';
				};
				int a = std::min(sel_col0_, grid_.cols - 1), b = a;
				while (a > 0 && word(a - 1)) --a;
				while (b < grid_.cols && word(b)) ++b;
				sel_col0_ = a;
				sel_col1_ = b;
				has_selection_ = b > a;
				selecting_ = false;
			}
			request_redraw();
		} else if (event.button == R_MOUSE_RIGHT) {
			paste_clipboard();
		}
		return true;
	case R_EVENT_MOUSE_MOVE:
		if (!selecting_) return false;
		cell_at(event.local_x, event.local_y, sel_row1_, sel_col1_);
		has_selection_ = sel_row1_ != sel_row0_ || sel_col1_ != sel_col0_;
		request_redraw();
		return true;
	case R_EVENT_MOUSE_UP:
		selecting_ = false;
		return true;
	case R_EVENT_MOUSE_WHEEL: {
		const int lines = static_cast<int>(std::round(event.wheel_y * (event.wheel_precise ? 1.0f : 3.0f)));
		if (lines == 0) return true;
		scroll_ = std::clamp(scroll_ + lines, 0, grid_.scrollback);
		has_selection_ = false;
		grid_stale_ = true;
		request_redraw();
		return true;
	}
	case R_EVENT_KEY_DOWN: return handle_key(event);
	case R_EVENT_TEXT: {
		const Ruint mods = event.modifiers;
		if (mods & (R_MOD_CTRL | R_MOD_SUPER)) return false;
#ifndef __APPLE__
		if (mods & R_MOD_ALT) return true; // sent as Alt+key by handle_key
#endif
		if (event.codepoint < 0x20 || event.codepoint == 0x7F) return true;
		scroll_ = 0;
		has_selection_ = false;
		terminal_->send_char(static_cast<char32_t>(event.codepoint), {});
		return true;
	}
	default: return false;
	}
}

bool TerminalView::handle_key(const REvent& event) {
	const Ruint mods = event.modifiers;
	const TermMods tm{ (mods & R_MOD_SHIFT) != 0, (mods & R_MOD_ALT) != 0, (mods & R_MOD_CTRL) != 0 };
	if ((mods & kCopyPasteMod) == kCopyPasteMod) {
		if (event.key == R_KEY_C) {
			copy_selection();
			return true;
		}
		if (event.key == R_KEY_V) {
			paste_clipboard();
			return true;
		}
	}
	// Cmd+anything else (macOS) belongs to the editor's shortcuts
	if (mods & R_MOD_SUPER) return false;

	auto special = [&](TermKey key, int fn = 0) {
		scroll_ = 0;
		has_selection_ = false;
		terminal_->send_key(key, fn, tm);
		return true;
	};
	switch (event.key) {
	case R_KEY_ENTER:
	case R_KEY_KP_ENTER: return special(TermKey::Enter);
	case R_KEY_TAB: return special(TermKey::Tab);
	case R_KEY_BACKSPACE: return special(TermKey::Backspace);
	case R_KEY_ESCAPE: return special(TermKey::Escape);
	case R_KEY_UP: return special(TermKey::Up);
	case R_KEY_DOWN: return special(TermKey::Down);
	case R_KEY_LEFT: return special(TermKey::Left);
	case R_KEY_RIGHT: return special(TermKey::Right);
	case R_KEY_INSERT: return special(TermKey::Insert);
	case R_KEY_DELETE: return special(TermKey::Delete);
	case R_KEY_HOME: return special(TermKey::Home);
	case R_KEY_END: return special(TermKey::End);
	case R_KEY_PAGE_UP:
		if (mods & R_MOD_SHIFT) {
			scroll_ = std::min(scroll_ + grid_.rows, grid_.scrollback);
			grid_stale_ = true;
			request_redraw();
			return true;
		}
		return special(TermKey::PageUp);
	case R_KEY_PAGE_DOWN:
		if (mods & R_MOD_SHIFT) {
			scroll_ = std::max(scroll_ - grid_.rows, 0);
			grid_stale_ = true;
			request_redraw();
			return true;
		}
		return special(TermKey::PageDown);
	default: break;
	}
	if (event.key >= R_KEY_F1 && event.key <= R_KEY_F12) return special(TermKey::F1, event.key - R_KEY_F1 + 1);

	// Ctrl+letter and Alt+letter: libvterm turns them into control codes / ESC prefixes
	const bool ctrl = (mods & R_MOD_CTRL) != 0;
#ifdef __APPLE__
	const bool alt = false; // Option composes characters on macOS: they come as text
#else
	const bool alt = (mods & R_MOD_ALT) != 0;
#endif
	if (ctrl || alt) {
		char32_t ch = 0;
		if (event.key >= R_KEY_A && event.key <= R_KEY_Z) ch = U'a' + static_cast<char32_t>(event.key - R_KEY_A);
		else if (event.key >= R_KEY_0 && event.key <= R_KEY_9) ch = U'0' + static_cast<char32_t>(event.key - R_KEY_0);
		else if (event.key == R_KEY_LEFT_BRACKET) ch = U'[';
		else if (event.key == R_KEY_RIGHT_BRACKET) ch = U']';
		else if (event.key == R_KEY_BACKSLASH) ch = U'\\';
		else if (event.key == R_KEY_SPACE) ch = U' ';
		else if (event.key == R_KEY_SLASH) ch = U'/';
		else if (event.key == R_KEY_MINUS) ch = U'-';
		if (ch) {
			scroll_ = 0;
			has_selection_ = false;
			terminal_->send_char(ch, { false, alt, ctrl });
			return true;
		}
	}
	return false;
}

void TerminalView::copy_selection() {
	if (!has_selection_) return;
	int r0 = sel_row0_, c0 = sel_col0_, r1 = sel_row1_, c1 = sel_col1_;
	if (r1 < r0 || (r1 == r0 && c1 < c0)) {
		std::swap(r0, r1);
		std::swap(c0, c1);
	}
	std::string text;
	for (int r = r0; r <= r1; ++r) {
		if (r > r0) text += '\n';
		text += grid_.row_text(r, r == r0 ? c0 : 0, r == r1 ? c1 : grid_.cols);
	}
	Rclipboard_set_text(text.c_str());
}

void TerminalView::paste_clipboard() {
	const char* text = Rclipboard_get_text();
	if (!text || !*text) return;
	scroll_ = 0;
	terminal_->paste(text);
}

} // namespace ed
