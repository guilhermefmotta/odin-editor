// The computer stays awake while an AI session works: a system-sleep assertion held only while
// some session is busy (its turn or its background tasks), released a little after the last one
// is done. The screen may still turn off; only the idle sleep of the system is held off.
//   macOS: IOPMAssertionCreateWithName (kIOPMAssertPreventUserIdleSystemSleep)
//   Windows: SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED) on the UI thread
//   Linux: a `systemd-inhibit --what=idle:sleep ... sleep infinity` child, killed on release
// Event-driven: the sessions say when they start and stop being busy; nothing polls.
#pragma once

#include <cstddef>
#include <functional>
#include <string>

namespace ed::power {

// [ai] keep_awake (default on): off releases a held assertion at once
void set_enabled(bool enabled);
bool enabled();
// a session (its key) is busy or not; the assertion follows "any session busy"
void set_busy(const std::string& key, bool busy);
// true while the assertion is held (the status bar's ☕)
bool holding();
// UI thread: the held state changed
void set_on_changed(std::function<void()> callback);
// seconds the assertion is kept after the last session is done (default 120)
void set_grace(double seconds);
// releases everything (the app is closing)
void shutdown();
// nothing busy: released now, without the grace (a session that only waits, for a usage limit's reset)
void release_idle();

// The computer woke from sleep (UI thread). macOS: the system says so (IORegisterForSystemPower);
// elsewhere nobody calls it, and has_wake_events() is false: a wait for a wall-clock time re-arms
// its timer in chunks instead (a timer may not count the time asleep).
int add_wake_listener(std::function<void()> callback);
void remove_wake_listener(int id);
bool has_wake_events();

// --- the logic without the system calls (tests) --------------------------------------------
// The decision: hold while something is busy, or until `release_at` once all are done.
struct Keeper {
	bool enabled = true;
	double grace = 120.0;
	double release_at = 0.0; // > 0: all done, released at that time
	size_t busy = 0;
	bool held = false;
	// a session changed (busy: how many are busy now); returns true when `held` changed
	bool update(size_t busy_now, double now) {
		busy = busy_now;
		const bool was = held;
		if (!enabled) {
			held = false;
			release_at = 0.0;
		} else if (busy > 0) {
			held = true;
			release_at = 0.0;
		} else if (held) {
			// all done: kept a little longer (the next turn often follows)
			if (release_at <= 0.0) release_at = now + grace;
			if (now >= release_at) {
				held = false;
				release_at = 0.0;
			}
		}
		return held != was;
	}
	// the grace timer fired; true when `held` changed
	bool tick(double now) {
		if (!held || busy > 0 || release_at <= 0.0 || now < release_at) return false;
		held = false;
		release_at = 0.0;
		return true;
	}
};

// The computer slept between two looks: the wall clock moved on, the clock that stops while the
// computer sleeps did not (a timer that did not fire for a while is no sleep). Returns the
// seconds it slept (0: it did not).
struct SleepDetector {
	double last_wall = 0.0, last_awake = 0.0;
	double threshold = 60.0;
	double tick(double wall, double awake) {
		const double slept = last_wall > 0.0 ? (wall - last_wall) - (awake - last_awake) : 0.0;
		last_wall = wall;
		last_awake = awake;
		return slept >= threshold ? slept : 0.0;
	}
	void reset() { last_wall = last_awake = 0.0; }
};

// a busy session with no word from it for `minutes` (0: never)
inline bool stalled(double silent_seconds, int minutes) { return minutes > 0 && silent_seconds >= minutes * 60.0; }

// the wall clock in seconds (it moves while the computer sleeps)
double wall_now();
// seconds the computer has been awake (stops while it sleeps)
double awake_now();

} // namespace ed::power
