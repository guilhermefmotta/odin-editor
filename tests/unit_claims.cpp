// Live file claims (src/workspace/claims): set / refreshed / released, who else holds a file now
// (stale ones and dead windows left out), the bots at work per folder, the merge two windows
// writing one table rely on, the overlap setting, the lines shown, the JSON kept.
#include "workspace/claims.hpp"

#include <cstdio>
#include <string>
#include <vector>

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

using namespace ed::claims;

Claim make(std::string path, std::string session, std::string name, int64_t now, int64_t pid = 1) {
	Claim c;
	c.path = std::move(path);
	c.session = std::move(session);
	c.name = std::move(name);
	c.heartbeat = now;
	c.pid = pid;
	return c;
}

void test_claims() {
	Table t;
	CHECK(claim(t, make("/w/shared.txt", "A1", "Maestro", 1000)));
	CHECK(t.claims.size() == 1 && t.claims[0].since == 1000);
	// the same again: nothing changes; later: its heartbeat moves, `since` stays
	CHECK(!claim(t, make("/w/shared.txt", "A1", "Maestro", 1000)));
	CHECK(claim(t, make("/w/shared.txt", "A1", "Maestro", 5000)));
	CHECK(t.claims.size() == 1 && t.claims[0].since == 1000 && t.claims[0].heartbeat == 5000);
	// spelled another way: the same file
	CHECK(!claim(t, make("/w//shared.txt", "A1", "", 4000)));
	// a second session on it
	CHECK(claim(t, make("/w/shared.txt", "A2", "Fixo", 6000)));
	std::vector<Claim> h = holders(t, "/w/shared.txt", "A2", 7000);
	CHECK(h.size() == 1 && h[0].session == "A1" && h[0].name == "Maestro");
	h = holders(t, "/w/shared.txt", "", 7000);
	CHECK(h.size() == 2 && h[0].session == "A1" && h[1].session == "A2"); // oldest first
	CHECK(holders(t, "/w/other.txt", "", 7000).empty());
	// stale: not refreshed for kStaleMs
	CHECK(holders(t, "/w/shared.txt", "A2", 5000 + kStaleMs + 1).empty());
	// its window died
	const Alive dead1 = [](int64_t pid) { return pid != 1; };
	CHECK(holders(t, "/w/shared.txt", "A2", 7000, dead1).empty());
	// heartbeats
	CHECK(heartbeat(t, "A1", 9000) && t.claims[0].heartbeat == 9000);
	CHECK(!heartbeat(t, "A1", 9000));
	// released
	CHECK(release_path(t, "/w/shared.txt", "A1") && t.claims.size() == 1);
	CHECK(!release_path(t, "/w/shared.txt", "A1"));
	CHECK(claim(t, make("/w/b.txt", "A2", "Fixo", 9000)));
	CHECK(release(t, "A2") == 2 && t.claims.empty());
	// prune
	Table p;
	claim(p, make("/w/a", "S1", "", 1000, 7));
	claim(p, make("/w/b", "S2", "", 1000 + kStaleMs, 8));
	CHECK(prune(p, 1000 + kStaleMs + 10) == 1 && p.claims.size() == 1 && p.claims[0].session == "S2");
	CHECK(prune(p, 1000 + kStaleMs + 10, [](int64_t pid) { return pid != 8; }) == 1 && p.claims.empty());
	// nothing claimed without a path or a session
	CHECK(!claim(p, make("", "S1", "", 1)) && !claim(p, make("/x", "", "", 1)));
}

void test_runners() {
	Table t;
	Runner a;
	a.session = "A1";
	a.name = "Maestro";
	a.heartbeat = 100;
	a.user = true;
	CHECK(run(t, a));
	CHECK(!run(t, a));
	Runner b = a;
	b.session = "B1";
	b.name = "Revi";
	b.user = false;
	CHECK(run(t, b));
	CHECK(runners(t, 200).size() == 2 && runners(t, 200, "A1").size() == 1);
	CHECK(runners(t, 100 + kStaleMs + 1).empty());
	CHECK(heartbeat(t, "B1", 500) && runners(t, 100 + kStaleMs + 1).size() == 1);
	CHECK(stop(t, "A1") && !stop(t, "A1") && t.running.size() == 1);
}

void test_merge() {
	// two windows: each keeps what it changed, takes the rest from the disk
	Table base;
	claim(base, make("/w/a", "X", "", 100));
	Table mine = base;
	claim(mine, make("/w/b", "M", "", 200)); // mine: new
	heartbeat(mine, "X", 300);               // mine: refreshed
	Table disk = base;
	claim(disk, make("/w/c", "D", "", 250)); // another window's new one
	Table out = merge(base, mine, disk);
	CHECK(out.claims.size() == 3);
	bool x_refreshed = false, has_c = false;
	for (const Claim& c : out.claims) {
		x_refreshed |= c.session == "X" && c.heartbeat == 300;
		has_c |= c.session == "D";
	}
	CHECK(x_refreshed && has_c);
	// another window released one this window did not touch: gone
	Table disk2 = base;
	release(disk2, "X");
	Table untouched = base;
	CHECK(merge(base, untouched, disk2).claims.empty());
	// this window released one: gone even though the disk still has it
	Table mine2 = base;
	release(mine2, "X");
	CHECK(merge(base, mine2, base).claims.empty());
	// runners merge the same way
	Table rb;
	Runner r;
	r.session = "R";
	r.heartbeat = 1;
	Table rm = rb;
	run(rm, r);
	Table rd = rb;
	Runner o = r;
	o.session = "O";
	run(rd, o);
	CHECK(merge(rb, rm, rd).running.size() == 2);
}

void test_setting_and_lines() {
	CHECK(effective("auto", true) == Overlap::Hold && effective("auto", false) == Overlap::Warn);
	CHECK(effective("", true) == Overlap::Hold);
	CHECK(effective("warn", true) == Overlap::Warn && effective("ask", false) == Overlap::Ask && effective("off", true) == Overlap::Off);
	CHECK(effective("serialize", false) == Overlap::Hold && effective("hold", false) == Overlap::Hold);
	CHECK(overlap_name(Overlap::Hold) == "hold" && overlap_of("hold") == Overlap::Hold && !overlap_of("auto"));
	CHECK(waiting_line("reviewer", "api.go") == "waiting: reviewer is editing api.go");
	CHECK(waiting_line("", "api.go") == "waiting: another bot is editing api.go");
	CHECK(short_path("/w/src/api.go") == "api.go" && short_path("/w/src/api.go", "/w") == "src/api.go" && short_path("/x/a.go", "/w") == "a.go");
	Claim c = make("/w/shared.txt", "A2", "Fixo", 0);
	const std::string note = overlap_note(c, "shared.txt", "Lint", "11:04");
	CHECK(note.find("shared.txt is also being edited by Fixo (session Lint) since 11:04") != std::string::npos);
	CHECK(folder_full_line(3, "wsA") == "3 bots already at work in wsA" && folder_full_line(1, "") == "1 bot already at work in this folder");
	CHECK(file_name("/w/api") == file_name("/w/api/") && file_name("/w/api") != file_name("/w/web"));
	CHECK(file_name("/w/api").size() == 16);
}

void test_json() {
	Table t;
	t.folder = "/w";
	Claim c = make("/w/a.go", "S1", "Revi", 1765, 42);
	c.bot = "revi";
	c.workspace = "w2";
	c.tool = "toolu_1";
	claim(t, c);
	Runner r;
	r.session = "S1";
	r.bot = "revi";
	r.name = "Revi";
	r.workspace = "w2";
	r.pid = 42;
	r.heartbeat = 1765;
	run(t, r);
	const auto back = parse(to_json(t).dump());
	CHECK(back && *back == t);
	CHECK(!parse("not json") && parse("{}") && parse("{}")->empty());
	// entries with no path / session are dropped
	const auto bad = parse(R"({"claims":[{"path":"","session":"x"},{"path":"/a","session":""}],"running":[{"session":""}]})");
	CHECK(bad && bad->empty());
}

} // namespace

int main() {
	test_claims();
	test_runners();
	test_merge();
	test_setting_and_lines();
	test_json();
	std::printf("%d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
