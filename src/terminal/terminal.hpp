// Terminal emulator model: one libvterm instance, a PTY and two I/O threads
// (port of terminal/terminal.odin).
//
//   reader  pty -> vterm_input_write (under mutex_) -> marks the grid dirty and
//           calls on_output (from the reader thread; the view coalesces it
//           into at most one hand-off to the UI thread in flight).
//   writer  waits for bytes produced by libvterm (keys, paste, replies to
//           queries), swaps the buffer out under the lock and writes it to the
//           PTY without holding it: a child that stops reading never wedges
//           the UI or the reader.
//   UI      keys / paste / resize take the lock briefly; drawing reads a
//           cached grid that is refreshed only when the output changed.
#pragma once

#include "terminal/pty.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct VTerm;
struct VTermScreen;
struct VTermState;

namespace ed {

struct TermCell {
	char32_t ch = 0; // 0: empty
	uint8_t fg[3] = { 0, 0, 0 }, bg[3] = { 0, 0, 0 };
	uint8_t width = 1; // 1, 2 (wide glyph), 0 (right half of a wide glyph)
	bool bold = false, italic = false, underline = false, reverse = false, strike = false;
	bool default_fg = true, default_bg = true;
};

// What the view draws: a copy of the visible grid.
struct TermGrid {
	int rows = 0, cols = 0;
	std::vector<TermCell> cells; // rows * cols, row-major
	int cursor_row = 0, cursor_col = 0;
	bool cursor_visible = true;
	int scrollback = 0; // lines available above
	int scroll = 0;     // lines scrolled back (clamped)
	bool exited = false;
	std::string title;

	const TermCell& at(int row, int col) const { return cells[static_cast<size_t>(row * cols + col)]; }
	std::string row_text(int row, int from_col = 0, int to_col = -1) const;
};

enum class TermKey { Enter, Tab, Backspace, Escape, Up, Down, Left, Right, Insert, Delete, Home, End, PageUp, PageDown, F1 };
struct TermMods {
	bool shift = false, alt = false, ctrl = false;
};

class Terminal {
public:
	static constexpr size_t kScrollbackMax = 5000;

	Terminal(int rows, int cols);
	~Terminal();
	Terminal(const Terminal&) = delete;
	Terminal& operator=(const Terminal&) = delete;

	// theme colors for "default" cells (also what reverse video swaps)
	void set_default_colors(const uint8_t fg[3], const uint8_t bg[3]);
	// spawns on a PTY (empty argv: the user's shell) and starts the threads
	bool start(std::vector<std::string> argv, const fs::path& cwd, const std::vector<std::string>& env);
	// the same on a pty made elsewhere (a remote shell: remote/remote_pty), given the grid's size
	bool start_with(const std::function<std::unique_ptr<Pty>(int rows, int cols)>& make);
	// called on the reader thread after output (and once when the child exits)
	void set_on_output(std::function<void()> callback) { on_output_ = std::move(callback); }

	void send_key(TermKey key, int function_number, TermMods mods);
	void send_char(char32_t ch, TermMods mods);
	void paste(std::string_view text);
	void resize(int rows, int cols);
	// feeds program output directly (tests, or a terminal without a process)
	void feed(std::string_view data);

	bool exited() const { return exited_; }
	// a program runs in the foreground, other than the process started (the shell's job)
	bool busy() const { return pty_ && !exited_ && pty_->busy(); }
	bool dirty() const { return dirty_; }
	int rows() const { return rows_; }
	int cols() const { return cols_; }
	// copies the visible grid, `scroll` lines back into the scrollback; clears dirty
	void snapshot(TermGrid& grid, int scroll);

private:
	friend struct TerminalCallbacks;
	void reader_loop();
	void writer_loop();
	void kick_writer();
	TermCell convert(const void* vterm_cell) const;

	VTerm* vt_ = nullptr;
	VTermScreen* screen_ = nullptr;
	VTermState* state_ = nullptr;
	int rows_ = 24, cols_ = 80;

	mutable std::mutex mutex_; // every libvterm call
	std::string out_;          // bytes waiting for the PTY (guarded)
	std::deque<std::vector<TermCell>> scrollback_; // guarded
	bool cursor_visible_ = true;
	std::string title_;

	std::unique_ptr<Pty> pty_;
	std::thread reader_, writer_;
	std::condition_variable write_ready_;
	std::atomic<bool> quit_{ false }, exited_{ false }, dirty_{ true };
	std::function<void()> on_output_;
};

} // namespace ed
