#include "core/draggable.hpp"

#include <algorithm>

namespace ed {

std::vector<Draggable*> Draggable::all_;
Draggable* Draggable::active_ = nullptr;
Rid Draggable::focus_at_press_ = R_INVALID_ID;

namespace {

// a dialog keeps this much room to the edges (Raven's margin + padding)
constexpr float kDialogRoom = 42.0f;

bool usable(Rid widget) { return widget != R_INVALID_ID && Ris_initialized() && Rwidget_is_valid(widget); }

void window_size(Rid widget, float& width, float& height) {
	int w = 0, h = 0;
	Rwindow_get_size(Rwidget_get_window(widget), &w, &h);
	width = static_cast<float>(w);
	height = static_cast<float>(h);
}

} // namespace

Draggable::Draggable(Kind kind, Rid panel, std::initializer_list<Rid> handles) : Draggable(kind, panel, handles, Home{}) {}

Draggable::Draggable(Kind kind, Rid panel, std::initializer_list<Rid> handles, Home home)
	: kind_(kind), panel_(panel), handles_(handles), home_(home) {
	// Containers and images are not hit: a press on the header reaches the
	// panel (events bubble up to the root of a popup), which checks where it was.
	if (panel_ != R_INVALID_ID) Rwidget_set_event_callback(panel_, &Draggable::on_panel_event, this);
	for (Rid handle : handles_) {
		if (handle != R_INVALID_ID) Rwidget_set_cursor(handle, R_CURSOR_MOVE);
	}
	all_.push_back(this);
}

Draggable::~Draggable() {
	if (active_ == this) active_ = nullptr;
	std::erase(all_, this);
	if (usable(panel_)) Rwidget_set_event_callback(panel_, nullptr, nullptr);
}

bool Draggable::on_handle(float x, float y) const {
	for (Rid handle : handles_) {
		if (!usable(handle) || Rwidget_get_visibility(handle) != R_VISIBLE) continue;
		float hx = 0, hy = 0, hw = 0, hh = 0;
		Rwidget_get_rect(handle, &hx, &hy, &hw, &hh);
		if (x >= hx && y >= hy && x < hx + hw && y < hy + hh) return true;
	}
	return false;
}

int Draggable::on_panel_event(Rid, const REvent* event, void* user_data) {
	auto* self = static_cast<Draggable*>(user_data);
	if (event->type != R_EVENT_MOUSE_DOWN || event->button != R_MOUSE_LEFT) return R_FALSE;
	// only what no child took (buttons and fields keep their clicks), on a header
	if (!self->on_handle(event->x, event->y)) return R_FALSE;
	if (event->clicks >= 2) {
		self->reset();
		return R_TRUE;
	}
	self->begin(*event);
	return R_TRUE;
}

void Draggable::begin(const REvent& event) {
	if (!usable(panel_)) return;
	float x = 0, y = 0, w = 0, h = 0;
	Rwidget_get_rect(panel_, &x, &y, &w, &h);
	grab_x_ = event.x;
	grab_y_ = event.y;
	start_x_ = x;
	start_y_ = y;
	start_offset_x_ = kind_ == Kind::Dialog && moved_ ? x_ : 0.0f;
	start_offset_y_ = kind_ == Kind::Dialog && moved_ ? y_ : 0.0f;
	focus_back_ = focus_at_press_;
	active_ = this;
}

bool Draggable::on_window_event(const REvent& event) {
	// the window moves the focus before widgets see a press: remember where it
	// was, so that a drag gives it back (the field of the palette keeps typing)
	if (event.type == R_EVENT_MOUSE_DOWN && !active_) focus_at_press_ = Rwindow_get_focused_widget(event.window);
	Draggable* self = active_;
	if (!self) return false;
	if (!usable(self->panel_)) {
		active_ = nullptr;
		return false;
	}
	switch (event.type) {
	case R_EVENT_MOUSE_MOVE:
		// a release seen by nobody (outside the window): the drag is over
		if (!Rwindow_is_mouse_button_down(event.window, R_MOUSE_LEFT)) {
			active_ = nullptr;
			return false;
		}
		self->drag_to(event.x, event.y);
		return true;
	case R_EVENT_MOUSE_UP:
		if (event.button != R_MOUSE_LEFT) return true;
		self->drag_to(event.x, event.y);
		active_ = nullptr;
		if (usable(self->focus_back_)) Rwidget_focus(self->focus_back_);
		return true;
	case R_EVENT_KEY_DOWN:
		if (event.key == R_KEY_ESCAPE) active_ = nullptr; // the panel stays where it is
		return false;
	default: return false;
	}
}

void Draggable::drag_to(float pointer_x, float pointer_y) {
	float x = 0, y = 0, w = 0, h = 0;
	Rwidget_get_rect(panel_, &x, &y, &w, &h);
	float win_w = 0, win_h = 0;
	window_size(panel_, win_w, win_h);
	float to_x = start_x_ + (pointer_x - grab_x_);
	float to_y = start_y_ + (pointer_y - grab_y_);
	switch (kind_) {
	case Kind::Popup:
		to_x = std::clamp(to_x, 0.0f, std::max(0.0f, win_w - w));
		to_y = std::clamp(to_y, 0.0f, std::max(0.0f, win_h - h));
		x_ = to_x;
		y_ = to_y;
		moved_ = true;
		Rpopup_move(panel_, x_, y_);
		break;
	case Kind::Dialog:
		to_x = std::clamp(to_x, kDialogRoom, std::max(kDialogRoom, win_w - w - kDialogRoom));
		to_y = std::clamp(to_y, kDialogRoom, std::max(kDialogRoom, win_h - h - kDialogRoom));
		x_ = start_offset_x_ + (to_x - start_x_);
		y_ = start_offset_y_ + (to_y - start_y_);
		moved_ = true;
		Rpopup_move(panel_, x_, y_);
		break;
	case Kind::Overlay: apply_overlay(to_x, to_y); break;
	}
}

void Draggable::apply_overlay(float x, float y) {
	const Rid parent = Rwidget_get_parent(panel_);
	if (parent == R_INVALID_ID) return;
	float px = 0, py = 0, pw = 0, ph = 0, sx = 0, sy = 0, w = 0, h = 0;
	Rwidget_get_rect(parent, &px, &py, &pw, &ph);
	Rwidget_get_rect(panel_, &sx, &sy, &w, &h);
	x = std::clamp(x, px, std::max(px, px + pw - w));
	y = std::clamp(y, py, std::max(py, py + ph - h));
	x_ = x - px; // kept relative to the overlay: it follows when the overlay moves
	y_ = y - py;
	moved_ = true;
	Rslot_set_halign(panel_, R_HALIGN_LEFT);
	Rslot_set_valign(panel_, R_VALIGN_TOP);
	Rslot_set_padding(panel_, x_, y_, 0.0f, 0.0f);
}

void Draggable::restore() {
	if (!moved_ || !usable(panel_)) return;
	switch (kind_) {
	case Kind::Popup:
	case Kind::Dialog: Rpopup_move(panel_, x_, y_); break;
	case Kind::Overlay: clamp(); break;
	}
}

void Draggable::reset() {
	if (active_ == this) active_ = nullptr;
	if (!usable(panel_)) return;
	moved_ = false;
	x_ = y_ = 0.0f;
	switch (kind_) {
	case Kind::Popup: break; // the next opening places it as the module does
	case Kind::Dialog: Rpopup_move(panel_, 0.0f, 0.0f); break;
	case Kind::Overlay:
		Rslot_set_halign(panel_, home_.halign);
		Rslot_set_valign(panel_, home_.valign);
		Rslot_set_padding(panel_, home_.left, home_.top, home_.right, home_.bottom);
		break;
	}
}

void Draggable::clamp() {
	if (kind_ != Kind::Overlay || !moved_ || !usable(panel_)) return;
	const Rid parent = Rwidget_get_parent(panel_);
	if (parent == R_INVALID_ID) return;
	float px = 0, py = 0, pw = 0, ph = 0;
	Rwidget_get_rect(parent, &px, &py, &pw, &ph);
	apply_overlay(px + x_, py + y_);
}

void Draggable::clamp_all() {
	for (Draggable* d : all_) d->clamp();
}

} // namespace ed
