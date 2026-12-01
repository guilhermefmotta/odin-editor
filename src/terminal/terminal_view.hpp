// A Terminal drawn by a Raven Custom widget: grid, cursor, selection,
// keyboard, wheel scrollback, copy / paste.
//
// Redraws happen only on output (coalesced: at most one hand-off from the
// reader thread to the UI thread in flight), input, or a resize.
#pragma once

#include "terminal/terminal.hpp"

#include <Raven.h>

#include <atomic>
#include <functional>
#include <memory>
#include <string>

namespace ed {

class TerminalView : public std::enable_shared_from_this<TerminalView> {
public:
	TerminalView(Rid font, float font_size);
	~TerminalView();
	TerminalView(const TerminalView&) = delete;
	TerminalView& operator=(const TerminalView&) = delete;

	// spawns the process; call once the view is owned by a shared_ptr
	bool start(std::vector<std::string> argv, const fs::path& cwd, const std::vector<std::string>& env);
	// a terminal on a pty made elsewhere (a remote shell)
	bool start_with(const std::function<std::unique_ptr<Pty>(int rows, int cols)>& make);

	Rid widget() const { return widget_; }
	Terminal& terminal() { return *terminal_; }
	bool alive() const { return !terminal_->exited(); }
	const std::string& title() const { return grid_.title; }

	// UI thread: output arrived, the title changed, the process exited
	void set_on_change(std::function<void()> callback) { on_change_ = std::move(callback); }
	// the widget is gone (its tab was closed)
	void set_on_destroyed(std::function<void()> callback) { on_destroyed_ = std::move(callback); }

	void copy_selection();
	void paste_clipboard();

private:
	void listen();
	static void on_paint(Rid widget, RPainter* painter, float width, float height, void* user_data);
	static int on_event(Rid widget, const REvent* event, void* user_data);
	static void on_destroy(Rid widget, void* user_data);
	void paint(RPainter* painter, float width, float height);
	bool handle(const REvent& event);
	bool handle_key(const REvent& event);
	void cell_at(float x, float y, int& row, int& col) const;
	bool selected(int row, int col) const;
	void output_arrived();
	void request_redraw() const;

	Rid widget_ = R_INVALID_ID;
	Rid font_ = R_INVALID_ID;
	float font_size_ = 13.0f;
	float cell_w_ = 8.0f, cell_h_ = 16.0f;
	static constexpr float kPadding = 8.0f;

	std::unique_ptr<Terminal> terminal_;
	TermGrid grid_;
	int scroll_ = 0; // lines scrolled back
	bool grid_stale_ = true;
	std::atomic<bool> post_pending_{ false };

	// selection, in grid cells (rows of the visible grid)
	bool selecting_ = false, has_selection_ = false;
	int sel_row0_ = 0, sel_col0_ = 0, sel_row1_ = 0, sel_col1_ = 0;

	std::function<void()> on_change_, on_destroyed_;
	// the theme colors given to libvterm for "default" cells
	bool colors_set_ = false;
	uint8_t default_fg_[3] = {}, default_bg_[3] = {};
	std::string last_title_;
	bool last_exited_ = false;
};

} // namespace ed
