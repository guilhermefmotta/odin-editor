// Floating panels (palette, find, dialogs, popups) moved by dragging their header.
//
// A press inside a header widget that no child took (labels, icons, padding:
// buttons and inputs keep their clicks) starts a drag; it is seen by the panel,
// whose event callback this class owns (panels must not set one of their own); the window
// event hook (EditorApp) then feeds the moves and the release here, so the
// drag goes on wherever the pointer goes. A double click on the header puts
// the panel back where it was laid out. Positions are remembered while the
// application runs.
#pragma once

#include <Raven.h>

#include <initializer_list>
#include <vector>

namespace ed {

class Draggable {
public:
	enum class Kind {
		Popup,   // shown with Rpopup_open: moved by Rpopup_move, window coordinates
		Dialog,  // shown with Rdialog_open / _run: an offset from the center of the window
		Overlay, // a child of an Overlay: moved by its slot (alignment top-left + padding)
	};

	// where an overlay panel sits before it is moved (Raven cannot read a slot back)
	struct Home {
		RHAlign halign = R_HALIGN_CENTER;
		RVAlign valign = R_VALIGN_TOP;
		float left = 0.0f, top = 0.0f, right = 0.0f, bottom = 0.0f;
	};

	Draggable(Kind kind, Rid panel, std::initializer_list<Rid> handles);
	Draggable(Kind kind, Rid panel, std::initializer_list<Rid> handles, Home home);
	~Draggable();
	Draggable(const Draggable&) = delete;
	Draggable& operator=(const Draggable&) = delete;

	// Puts the panel where it was dragged to (popups: call right after
	// Rpopup_open; overlay panels: when shown). Nothing when it never moved.
	void restore();
	// Back to where the layout puts it.
	void reset();
	// Where reset() puts an overlay panel from now on.
	void set_home(Home home) { home_ = home; }

	// From the window event hook: R_TRUE when the event belongs to a drag.
	static bool on_window_event(const REvent& event);
	// After the window was resized: overlay panels stay inside their overlay.
	static void clamp_all();

private:
	static int on_panel_event(Rid widget, const REvent* event, void* user_data);
	bool on_handle(float x, float y) const;
	void begin(const REvent& event);
	void drag_to(float pointer_x, float pointer_y);
	void apply_overlay(float x, float y); // window coordinates of the top-left corner
	void clamp();

	Kind kind_;
	Rid panel_;
	std::vector<Rid> handles_;

	bool moved_ = false;
	float x_ = 0.0f, y_ = 0.0f; // Popup: top-left in the window; Overlay: in the overlay; Dialog: offset from center

	// the drag in progress
	float grab_x_ = 0.0f, grab_y_ = 0.0f;  // pointer at the press
	float start_x_ = 0.0f, start_y_ = 0.0f; // panel top-left at the press
	float start_offset_x_ = 0.0f, start_offset_y_ = 0.0f;

	Home home_; // overlay panels, for reset()
	Rid focus_back_ = R_INVALID_ID; // had the keyboard before the press; gets it back

	static std::vector<Draggable*> all_;
	static Draggable* active_;
	static Rid focus_at_press_;
};

} // namespace ed
