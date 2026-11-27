// Thin C++ helpers over Raven's C API: thread hand-off, RAII timers, widget lookup.
#pragma once

#include <Raven.h>

#include <functional>
#include <string>
#include <string_view>

namespace ed {

// Runs `task` on the UI thread during the next frame. Thread-safe; wakes the loop.
void post_ui(std::function<void()> task);

// Runs `task` on a worker thread of the editor's own pool (not Raven's job system: a frame's
// parallel paint waits on its jobs by running queued ones, so a blocking task there (git, a CLI,
// a big read) would run on the UI thread and freeze it). At most a few at once; the rest queue.
void run_async(std::function<void()> task);

// The same for the slow network CLIs (glab / gh / docker): their own small lane, so a burst of
// them never holds every worker the editor's file and git work needs.
void run_async_slow(std::function<void()> task);

// A Raven timer that owns its callback and is destroyed with the object.
class Timer {
public:
	Timer() = default;
	~Timer() { cancel(); }
	Timer(const Timer&) = delete;
	Timer& operator=(const Timer&) = delete;

	// (Re)starts the timer: a pending one is cancelled first. Debouncing is start() per event.
	void start(double seconds, bool repeat, std::function<void()> callback);
	void cancel();
	bool active() const;

private:
	static void fire(Rid timer, void* user_data);
	Rid id_ = R_INVALID_ID;
	bool repeat_ = false;
	std::function<void()> callback_;
};

// Rwidget_find that reports a missing name (a mismatch between code and XML).
Rid find_widget(Rid scope, const char* name);

// Small conveniences
void set_text(Rid label, std::string_view text);
void set_visible(Rid widget, bool visible);
void set_class(Rid widget, const char* style_class, bool on);

} // namespace ed
