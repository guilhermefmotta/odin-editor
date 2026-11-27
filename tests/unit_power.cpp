// core/power: when the computer is kept awake, when a sleep or a stall is seen (no system call).
#include "core/power.hpp"

#include <cstdio>

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(condition)                                                    \
	do {                                                                    \
		++g_checks;                                                         \
		if (!(condition)) {                                                 \
			++g_failures;                                                   \
			std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #condition); \
		}                                                                   \
	} while (0)

void test_keeper() {
	using ed::power::Keeper;
	Keeper k;
	k.grace = 120.0;
	// nothing busy: nothing held
	CHECK(!k.update(0, 0.0));
	CHECK(!k.held);
	// a session works: held
	CHECK(k.update(1, 1.0));
	CHECK(k.held);
	// a second one: still held, no change
	CHECK(!k.update(2, 2.0));
	// all done: kept for the grace
	CHECK(!k.update(0, 10.0));
	CHECK(k.held);
	CHECK(k.release_at == 130.0);
	CHECK(!k.tick(100.0));
	CHECK(k.held);
	// busy again inside the grace: the release is called off
	CHECK(!k.update(1, 110.0));
	CHECK(k.release_at == 0.0);
	CHECK(!k.tick(500.0));
	CHECK(k.held);
	// done, then the grace runs out
	CHECK(!k.update(0, 200.0));
	CHECK(k.tick(320.0));
	CHECK(!k.held);
	// turned off: released at once, never held
	CHECK(k.update(1, 400.0));
	k.enabled = false;
	CHECK(k.update(1, 401.0));
	CHECK(!k.held);
	CHECK(!k.update(1, 402.0));
	// no grace: released at once
	Keeper n;
	n.grace = 0.0;
	n.update(1, 0.0);
	CHECK(n.update(0, 5.0));
	CHECK(!n.held);
}

void test_sleep_and_stall() {
	ed::power::SleepDetector d;
	CHECK(d.tick(1000.0, 50.0) == 0.0); // the first look
	CHECK(d.tick(1000.25, 50.25) == 0.0);
	// a timer that did not fire for 90 s: both clocks moved, no sleep
	CHECK(d.tick(1090.25, 140.25) == 0.0);
	// an hour asleep: the wall clock moved, the awake one barely
	CHECK(d.tick(4690.25, 140.5) == 3599.75);
	CHECK(d.tick(4690.5, 140.75) == 0.0);
	// 30 s asleep: under the threshold
	CHECK(d.tick(4720.5, 140.75) == 0.0);
	d.reset();
	CHECK(d.tick(99999.0, 1.0) == 0.0); // after a reset: nothing to compare
	CHECK(!ed::power::stalled(599.0, 10));
	CHECK(ed::power::stalled(600.0, 10));
	CHECK(!ed::power::stalled(1e9, 0)); // 0: never
}

} // namespace

int main() {
	test_keeper();
	test_sleep_and_stall();
	std::printf("%d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
