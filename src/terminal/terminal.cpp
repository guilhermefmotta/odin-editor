#include "terminal/terminal.hpp"

#include <vterm.h>

#include <algorithm>

namespace ed {

namespace {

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

VTermModifier modifier(TermMods mods) {
	int m = VTERM_MOD_NONE;
	if (mods.shift) m |= VTERM_MOD_SHIFT;
	if (mods.alt) m |= VTERM_MOD_ALT;
	if (mods.ctrl) m |= VTERM_MOD_CTRL;
	return static_cast<VTermModifier>(m);
}

} // namespace

std::string TermGrid::row_text(int row, int from_col, int to_col) const {
	if (to_col < 0 || to_col > cols) to_col = cols;
	std::string text;
	for (int c = std::max(0, from_col); c < to_col; ++c) {
		const TermCell& cell = at(row, c);
		if (cell.width == 0) continue;
		append_utf8(text, cell.ch ? cell.ch : U' ');
	}
	while (!text.empty() && text.back() == ' ') text.pop_back();
	return text;
}

// libvterm calls these with the terminal's lock held (from whichever thread called libvterm).
struct TerminalCallbacks {
	static void output(const char* s, size_t n, void* user) { static_cast<Terminal*>(user)->out_.append(s, n); }

	static int settermprop(VTermProp prop, VTermValue* value, void* user) {
		auto* t = static_cast<Terminal*>(user);
		switch (prop) {
		case VTERM_PROP_CURSORVISIBLE: t->cursor_visible_ = value->boolean != 0; break;
		case VTERM_PROP_TITLE:
			if (value->string.initial) t->title_.clear();
			if (value->string.str && t->title_.size() < 256) t->title_.append(value->string.str, std::min<size_t>(value->string.len, 256));
			break;
		default: break;
		}
		return 1;
	}

	static int bell(void*) { return 1; }

	static int pushline(int cols, const VTermScreenCell* cells, void* user) {
		auto* t = static_cast<Terminal*>(user);
		int n = cols;
		// trailing blanks cost nothing
		while (n > 0 && cells[n - 1].chars[0] == 0 && VTERM_COLOR_IS_DEFAULT_BG(&cells[n - 1].bg)) --n;
		std::vector<TermCell> line;
		line.reserve(static_cast<size_t>(n));
		for (int i = 0; i < n; ++i) line.push_back(t->convert(&cells[i]));
		t->scrollback_.push_back(std::move(line));
		if (t->scrollback_.size() > Terminal::kScrollbackMax) t->scrollback_.pop_front();
		return 1;
	}

	static int popline(int cols, VTermScreenCell* cells, void* user) {
		auto* t = static_cast<Terminal*>(user);
		if (t->scrollback_.empty()) return 0;
		const std::vector<TermCell> line = std::move(t->scrollback_.back());
		t->scrollback_.pop_back();
		for (int i = 0; i < cols; ++i) {
			VTermScreenCell& vc = cells[i];
			vc = VTermScreenCell{};
			vc.width = 1;
			vterm_state_get_default_colors(t->state_, &vc.fg, &vc.bg);
			if (i >= static_cast<int>(line.size())) continue;
			const TermCell& c = line[static_cast<size_t>(i)];
			vc.chars[0] = c.ch;
			vc.width = static_cast<char>(c.width);
			if (!c.default_fg) vterm_color_rgb(&vc.fg, c.fg[0], c.fg[1], c.fg[2]);
			if (!c.default_bg) vterm_color_rgb(&vc.bg, c.bg[0], c.bg[1], c.bg[2]);
			vc.attrs.bold = c.bold;
			vc.attrs.italic = c.italic;
			vc.attrs.underline = c.underline ? 1 : 0;
			vc.attrs.reverse = c.reverse;
			vc.attrs.strike = c.strike;
		}
		return 1;
	}

	static int sb_clear(void* user) {
		static_cast<Terminal*>(user)->scrollback_.clear();
		return 1;
	}
};

namespace {
const VTermScreenCallbacks kScreenCallbacks = {
	nullptr, // damage
	nullptr, // moverect
	nullptr, // movecursor
	&TerminalCallbacks::settermprop,
	&TerminalCallbacks::bell,
	nullptr, // resize
	&TerminalCallbacks::pushline,
	&TerminalCallbacks::popline,
	&TerminalCallbacks::sb_clear,
};
} // namespace

Terminal::Terminal(int rows, int cols) : rows_(std::max(rows, 1)), cols_(std::max(cols, 1)) {
	vt_ = vterm_new(rows_, cols_);
	vterm_set_utf8(vt_, 1);
	vterm_output_set_callback(vt_, &TerminalCallbacks::output, this);
	state_ = vterm_obtain_state(vt_);
	screen_ = vterm_obtain_screen(vt_);
	vterm_screen_set_callbacks(screen_, &kScreenCallbacks, this);
	vterm_screen_enable_altscreen(screen_, 1);
	vterm_screen_set_damage_merge(screen_, VTERM_DAMAGE_SCROLL);
	vterm_screen_reset(screen_, 1);
}

Terminal::~Terminal() {
	if (pty_) {
		pty_->hang_up();
		quit_ = true;
		write_ready_.notify_all();
		if (reader_.joinable()) reader_.join();
		if (writer_.joinable()) writer_.join();
		pty_.reset();
	}
	vterm_free(vt_);
}

void Terminal::set_default_colors(const uint8_t fg[3], const uint8_t bg[3]) {
	std::lock_guard lock(mutex_);
	VTermColor f, b;
	vterm_color_rgb(&f, fg[0], fg[1], fg[2]);
	vterm_color_rgb(&b, bg[0], bg[1], bg[2]);
	vterm_screen_set_default_colors(screen_, &f, &b);
	dirty_ = true;
}

bool Terminal::start(std::vector<std::string> argv, const fs::path& cwd, const std::vector<std::string>& env) {
	if (argv.empty()) argv = Pty::default_shell();
	std::vector<std::string> full_env = { "TERM=xterm-256color", "COLORTERM=truecolor", "TERM_PROGRAM=custom_editor" };
	full_env.insert(full_env.end(), env.begin(), env.end());
	pty_ = Pty::spawn(argv, cwd, full_env, rows_, cols_);
	if (!pty_) return false;
	reader_ = std::thread([this] { reader_loop(); });
	writer_ = std::thread([this] { writer_loop(); });
	return true;
}

bool Terminal::start_with(const std::function<std::unique_ptr<Pty>(int rows, int cols)>& make) {
	pty_ = make(rows_, cols_);
	if (!pty_) return false;
	reader_ = std::thread([this] { reader_loop(); });
	writer_ = std::thread([this] { writer_loop(); });
	return true;
}

void Terminal::reader_loop() {
	std::vector<char> buffer(64 * 1024);
	while (!quit_) {
		const Pty::ReadResult r = pty_->read(buffer.data(), buffer.size(), 50);
		if (r.bytes > 0) feed(std::string_view(buffer.data(), r.bytes));
		if (r.eof) break;
	}
	exited_ = true;
	dirty_ = true;
	if (on_output_) on_output_();
}

void Terminal::writer_loop() {
	std::string local;
	for (;;) {
		{
			std::unique_lock lock(mutex_);
			write_ready_.wait(lock, [this] { return quit_ || !out_.empty(); });
			if (quit_) return;
			local.swap(out_); // no copy
		}
		if (!local.empty() && !pty_->write(local)) return;
		local.clear();
	}
}

void Terminal::kick_writer() {
	if (pty_) write_ready_.notify_one();
}

void Terminal::feed(std::string_view data) {
	bool has_out;
	{
		std::lock_guard lock(mutex_);
		vterm_input_write(vt_, data.data(), data.size());
		vterm_screen_flush_damage(screen_);
		has_out = !out_.empty(); // replies to queries (DA, DSR...)
	}
	dirty_ = true;
	if (has_out) kick_writer();
	if (on_output_ && pty_) on_output_();
}

void Terminal::send_key(TermKey key, int function_number, TermMods mods) {
	VTermKey vk = VTERM_KEY_NONE;
	switch (key) {
	case TermKey::Enter: vk = VTERM_KEY_ENTER; break;
	case TermKey::Tab: vk = VTERM_KEY_TAB; break;
	case TermKey::Backspace: vk = VTERM_KEY_BACKSPACE; break;
	case TermKey::Escape: vk = VTERM_KEY_ESCAPE; break;
	case TermKey::Up: vk = VTERM_KEY_UP; break;
	case TermKey::Down: vk = VTERM_KEY_DOWN; break;
	case TermKey::Left: vk = VTERM_KEY_LEFT; break;
	case TermKey::Right: vk = VTERM_KEY_RIGHT; break;
	case TermKey::Insert: vk = VTERM_KEY_INS; break;
	case TermKey::Delete: vk = VTERM_KEY_DEL; break;
	case TermKey::Home: vk = VTERM_KEY_HOME; break;
	case TermKey::End: vk = VTERM_KEY_END; break;
	case TermKey::PageUp: vk = VTERM_KEY_PAGEUP; break;
	case TermKey::PageDown: vk = VTERM_KEY_PAGEDOWN; break;
	case TermKey::F1: vk = static_cast<VTermKey>(VTERM_KEY_FUNCTION_0 + std::clamp(function_number, 1, 12)); break;
	}
	{
		std::lock_guard lock(mutex_);
		vterm_keyboard_key(vt_, vk, modifier(mods));
	}
	kick_writer();
}

void Terminal::send_char(char32_t ch, TermMods mods) {
	{
		std::lock_guard lock(mutex_);
		vterm_keyboard_unichar(vt_, static_cast<uint32_t>(ch), modifier(mods));
	}
	kick_writer();
}

void Terminal::paste(std::string_view text) {
	{
		std::lock_guard lock(mutex_);
		// bracketed when the program asked for it; newlines become CR, as a terminal sends them
		vterm_keyboard_start_paste(vt_);
		out_.reserve(out_.size() + text.size());
		for (size_t i = 0; i < text.size(); ++i) {
			char c = text[i];
			if (c == '\r' && i + 1 < text.size() && text[i + 1] == '\n') continue;
			if (c == '\n') c = '\r';
			if (c == 0x1b) continue; // a pasted ESC must not end the bracket early
			out_ += c;
		}
		vterm_keyboard_end_paste(vt_);
	}
	kick_writer();
}

void Terminal::resize(int rows, int cols) {
	rows = std::max(rows, 1);
	cols = std::max(cols, 1);
	if (rows == rows_ && cols == cols_) return;
	{
		std::lock_guard lock(mutex_);
		rows_ = rows;
		cols_ = cols;
		vterm_set_size(vt_, rows, cols);
		vterm_screen_flush_damage(screen_);
	}
	if (pty_) pty_->resize(rows, cols);
	dirty_ = true;
}

TermCell Terminal::convert(const void* cell) const {
	const auto* vc = static_cast<const VTermScreenCell*>(cell);
	TermCell c;
	c.ch = vc->chars[0];
	c.width = static_cast<uint8_t>(vc->width);
	c.bold = vc->attrs.bold;
	c.italic = vc->attrs.italic;
	c.underline = vc->attrs.underline != 0;
	c.reverse = vc->attrs.reverse;
	c.strike = vc->attrs.strike;
	c.default_fg = VTERM_COLOR_IS_DEFAULT_FG(&vc->fg);
	c.default_bg = VTERM_COLOR_IS_DEFAULT_BG(&vc->bg);
	VTermColor fg = vc->fg, bg = vc->bg;
	vterm_screen_convert_color_to_rgb(screen_, &fg);
	vterm_screen_convert_color_to_rgb(screen_, &bg);
	c.fg[0] = fg.rgb.red;
	c.fg[1] = fg.rgb.green;
	c.fg[2] = fg.rgb.blue;
	c.bg[0] = bg.rgb.red;
	c.bg[1] = bg.rgb.green;
	c.bg[2] = bg.rgb.blue;
	return c;
}

void Terminal::snapshot(TermGrid& grid, int scroll) {
	dirty_ = false;
	std::lock_guard lock(mutex_);
	grid.rows = rows_;
	grid.cols = cols_;
	grid.cells.resize(static_cast<size_t>(rows_ * cols_));
	grid.scrollback = static_cast<int>(scrollback_.size());
	grid.scroll = std::clamp(scroll, 0, grid.scrollback);
	grid.exited = exited_;
	TermCell blank;
	for (int r = 0; r < rows_; ++r) {
		const int line = r - grid.scroll; // < 0: scrollback
		TermCell* dst = &grid.cells[static_cast<size_t>(r * cols_)];
		if (line >= 0) {
			for (int c = 0; c < cols_; ++c) {
				VTermScreenCell vc;
				vterm_screen_get_cell(screen_, VTermPos{ line, c }, &vc);
				dst[c] = convert(&vc);
			}
		} else {
			const auto& src = scrollback_[static_cast<size_t>(grid.scrollback + line)];
			const int n = std::min(static_cast<int>(src.size()), cols_);
			std::copy_n(src.begin(), n, dst);
			std::fill(dst + n, dst + cols_, blank);
		}
	}
	VTermPos pos;
	vterm_state_get_cursorpos(state_, &pos);
	grid.cursor_row = pos.row + grid.scroll;
	grid.cursor_col = pos.col;
	grid.cursor_visible = cursor_visible_ && grid.cursor_row < rows_ && grid.scroll == 0 && !grid.exited;
	grid.title = title_;
}

} // namespace ed
