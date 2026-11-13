#include "core/raven.hpp"

#include <cstdio>
#include <memory>

namespace ed {

namespace {

void run_boxed(void* user_data) {
	std::unique_ptr<std::function<void()>> task(static_cast<std::function<void()>*>(user_data));
	(*task)();
}

} // namespace

void post_ui(std::function<void()> task) {
	Rtask_post(run_boxed, new std::function<void()>(std::move(task)));
}

void run_async(std::function<void()> task) {
	Rtask_run_async(run_boxed, new std::function<void()>(std::move(task)));
}

void Timer::start(double seconds, bool repeat, std::function<void()> callback) {
	cancel();
	callback_ = std::move(callback);
	repeat_ = repeat;
	id_ = Rtimer_create(seconds, repeat ? R_TRUE : R_FALSE, &Timer::fire, this);
}

void Timer::cancel() {
	if (id_ != R_INVALID_ID && Ris_initialized() && Rtimer_is_valid(id_)) Rtimer_destroy(id_);
	id_ = R_INVALID_ID;
}

bool Timer::active() const { return id_ != R_INVALID_ID && Rtimer_is_valid(id_); }

void Timer::fire(Rid timer, void* user_data) {
	auto* self = static_cast<Timer*>(user_data);
	(void)timer;
	if (!self->repeat_) self->id_ = R_INVALID_ID;
	// the callback may restart or destroy the timer: call a copy
	auto callback = self->callback_;
	if (callback) callback();
}

Rid find_widget(Rid scope, const char* name) {
	Rid widget = Rwidget_find(scope, name);
	if (widget == R_INVALID_ID) std::fprintf(stderr, "workspace.xml: no widget named \"%s\"\n", name);
	return widget;
}

void set_text(Rid label, std::string_view text) {
	if (label == R_INVALID_ID) return;
	std::string copy(text);
	// a label, or a button showing text (the same helper serves both)
	if (Rwidget_get_type(label) == R_WIDGET_BUTTON) Rbutton_set_text(label, copy.c_str());
	else Rlabel_set_text(label, copy.c_str());
}

void set_visible(Rid widget, bool visible) {
	if (widget != R_INVALID_ID) Rwidget_set_visibility(widget, visible ? R_VISIBLE : R_COLLAPSED);
}

void set_class(Rid widget, const char* style_class, bool on) {
	if (widget == R_INVALID_ID) return;
	if (on) Rwidget_add_class(widget, style_class);
	else Rwidget_remove_class(widget, style_class);
}

} // namespace ed
