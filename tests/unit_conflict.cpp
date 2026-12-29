// Two writers on one file (src/workspace/conflict_model, the Compare modal): parts lined up on the
// base, one-sided parts taken from their side, conflicts starting on B (the file now), take A /
// take B / take both / edited, the final newline, the summary the ledger keeps, the message that
// sends the conflict back to a bot, and the writers' post-write snapshots in the ledger's JSON.
#include "workspace/change_ledger.hpp"
#include "workspace/conflict_model.hpp"

#include <cstdio>
#include <optional>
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

using namespace ed;
using namespace ed::wsconflict;

const char* kBase = "one\ntwo\nthree\nfour\nfive\n";
const char* kA = "ONE\ntwo\nthree-a\nfour\nfive\n";  // A: line 1 alone, line 3 too
const char* kB = "one\ntwo\nthree-b\nfour\nFIVE\n";  // B: line 3 too, line 5 alone

void test_parts() {
	Compare c = build(kBase, kA, kB);
	CHECK(c.parts.size() == 3);
	CHECK(c.conflicts() == 1);
	CHECK(c.parts[0].by_a && !c.parts[0].by_b && c.parts[0].choice == Choice::A);
	CHECK(c.parts[1].conflict && c.parts[1].choice == Choice::B);
	CHECK(c.parts[1].base_line == 2);
	CHECK(c.parts[2].by_b && !c.parts[2].by_a && c.parts[2].choice == Choice::B);
	// the start: the one-sided parts of both, the conflict as the file has it now
	CHECK(c.result() == "ONE\ntwo\nthree-b\nfour\nFIVE\n");
	CHECK(c.changes_file()); // A's line 1 goes in
}

void test_choices() {
	Compare c = build(kBase, kA, kB);
	CHECK(choose(c, 1, Choice::A));
	CHECK(c.result() == "ONE\ntwo\nthree-a\nfour\nFIVE\n");
	CHECK(choose(c, 1, Choice::Both));
	CHECK(c.result() == "ONE\ntwo\nthree-a\nthree-b\nfour\nFIVE\n");
	CHECK(choose(c, 1, Choice::Edited, "three-merged"));
	CHECK(c.result() == "ONE\ntwo\nthree-merged\nfour\nFIVE\n");
	CHECK(choose(c, 1, Choice::Edited, "")); // edited away
	CHECK(c.result() == "ONE\ntwo\nfour\nFIVE\n");
	CHECK(!choose(c, 9, Choice::A));
	choose_all(c, Choice::B);
	CHECK(c.parts[1].choice == Choice::B && c.parts[0].choice == Choice::A); // conflicts only
	// every part from B: the file now, nothing written
	choose(c, 0, Choice::B);
	CHECK(!c.changes_file());
}

void test_newline_and_same() {
	// no final newline in the file now: kept
	Compare c = build("a\nb", "a\nB1", "a\nB2");
	CHECK(c.conflicts() == 1);
	choose(c, 0, Choice::A);
	CHECK(c.result() == "a\nB1");
	// the same change on both sides: no conflict, taken once even as "both"
	Compare s = build("x\ny\n", "x\nY\n", "x\nY\n");
	CHECK(s.conflicts() == 0);
	choose(s, 0, Choice::Both);
	CHECK(s.result() == "x\nY\n");
	// a new file both wrote
	Compare n = build("", "alpha\n", "beta\n");
	CHECK(n.conflicts() == 1);
	choose(n, 0, Choice::Both);
	CHECK(n.result() == "alpha\nbeta\n");
}

void test_texts() {
	Compare c = build(kBase, kA, kB);
	choose(c, 1, Choice::Both);
	const std::string s = summary(c, "Maestro", "Fixo");
	CHECK(s == "A: Maestro, B: Fixo; 1 conflicting part: take both 1");
	const std::string m = bot_message(c, "api/shared.txt", "Maestro", "Fixo");
	CHECK(m.find("api/shared.txt") != std::string::npos);
	CHECK(m.find("Conflict 1 (line 3 of the base)") != std::string::npos);
	CHECK(m.find("A (Maestro):\n```\nthree-a\n```") != std::string::npos);
	CHECK(m.find("B (Fixo):\n```\nthree-b\n```") != std::string::npos);
	CHECK(choice_name(Choice::Edited) == "edited");
}

void test_ledger_snapshots() {
	wsledger::Ledger l;
	wsledger::Change a{ "/w/s.txt", wsledger::Origin::Ai, wsledger::Base::Blob, "b0", false, 10, "s1", "t1", "maestro" };
	CHECK(wsledger::record(l, a));
	wsledger::Change b{ "/w/s.txt", wsledger::Origin::Ai, wsledger::Base::Blob, "b0", false, 20, "s2", "t2", "fixo" };
	CHECK(wsledger::record(l, b));
	CHECK(wsledger::set_after(l, "/w/s.txt", "s1", "h1"));
	CHECK(!wsledger::set_after(l, "/w/s.txt", "s1", "h1")); // already so
	CHECK(wsledger::set_after(l, "/w/s.txt", "s2", "h2"));
	CHECK(!wsledger::set_after(l, "/w/s.txt", "nobody", "h3"));
	CHECK(wsledger::blobs(l).count("h1") && wsledger::blobs(l).count("h2"));
	CHECK(wsledger::set_resolution(l, "/w/s.txt", "A: Maestro, B: Fixo; take A 1", 30));
	const auto back = wsledger::parse(wsledger::to_json(l).dump());
	CHECK(back && *back == l);
	const wsledger::Entry* e = back ? back->find("/w/s.txt") : nullptr;
	CHECK(e && e->writers.size() == 2 && e->writers[0].after == "h1" && e->resolution.find("take A") != std::string::npos && e->resolved_at == 30);
	// a pair to compare: the earlier writer with a snapshot (A) and the later (B)
	const auto pair = wsledger::conflict_pair(*e);
	CHECK(pair && pair->first.session == "s1" && pair->second.session == "s2");
	wsledger::Entry one = *e;
	one.writers.resize(1);
	CHECK(!wsledger::conflict_pair(one));
}

} // namespace

// two writers whose turns overlapped: the entry is in conflict until resolved; a new overlap after a
// resolution opens it again; kept in the JSON; the writers Compare may pick as A, other workspaces' too
void test_conflict_mark() {
	using namespace ed::wsledger;
	Ledger l;
	Change c;
	c.path = "/w/shared.txt";
	c.base = Base::Blob;
	c.blob = "base";
	c.now = 100;
	c.session = "A1";
	CHECK(record(l, c));
	c.now = 200;
	c.session = "A2";
	CHECK(record(l, c));
	CHECK(set_after(l, "/w/shared.txt", "A1", "h1"));
	CHECK(set_after(l, "/w/shared.txt", "A2", "h2"));
	const Entry* e = l.find("/w/shared.txt");
	CHECK(e && !open_conflict(*e));
	CHECK(!mark_conflict(l, "/w/none.txt", "A1", "", 210));
	CHECK(!mark_conflict(l, "/w/shared.txt", "", "", 210));
	CHECK(mark_conflict(l, "/w/shared.txt", "A1", "", 210));
	e = l.find("/w/shared.txt");
	CHECK(open_conflict(*e) && e->conflict_with == "A1" && e->conflict_workspace.empty());
	// kept across a save
	const std::optional<Ledger> back = parse(to_json(l).dump());
	CHECK(back && back->find("/w/shared.txt") && open_conflict(*back->find("/w/shared.txt")) && back->find("/w/shared.txt")->conflict_with == "A1");
	// resolved: closed; a later overlap opens it again (even in the same ms)
	CHECK(set_resolution(l, "/w/shared.txt", "take A 1", 300));
	CHECK(!open_conflict(*l.find("/w/shared.txt")));
	CHECK(mark_conflict(l, "/w/shared.txt", "A1", "ws2", 300));
	CHECK(open_conflict(*l.find("/w/shared.txt")) && l.find("/w/shared.txt")->conflict_workspace == "ws2");
	// a ledger of an older Odin: no conflict
	const std::optional<Ledger> old = parse(R"({"version":1,"files":[{"path":"/w/x","origin":"ai","base":"none","first":1,"last":2,"session":"S"}]})");
	CHECK(old && old->find("/w/x") && !open_conflict(*old->find("/w/x")));
	// the candidates: B (latest) left out, this workspace's first by time, another workspace's writer too
	const Entry mine = *l.find("/w/shared.txt");
	CHECK(latest_writer(mine) && latest_writer(mine)->session == "A2");
	Entry theirs;
	theirs.path = "/w/shared.txt";
	theirs.writers.push_back({ "B7", "fixo", 150, 250, "t", "h7" });
	theirs.writers.push_back({ "A2", "", 200, 200, "t", "h2" }); // B itself in their ledger: left out
	theirs.writers.push_back({ "B8", "", 150, 160, "t", "" });   // no snapshot: left out
	const std::vector<Candidate> all = compare_candidates(mine, "A2", { { "ws2", &theirs } });
	CHECK(all.size() == 2);
	CHECK(all.size() == 2 && all[0].writer.session == "B7" && all[0].workspace == "ws2"); // the latest write first
	CHECK(all.size() == 2 && all[1].writer.session == "A1" && all[1].workspace.empty());
	const std::vector<Candidate> pref = compare_candidates(mine, "A2", { { "ws2", &theirs } }, "A1");
	CHECK(!pref.empty() && pref[0].writer.session == "A1"); // the one it overlapped with first
	CHECK(compare_candidates(mine, "A2", {}).size() == 1);
}

int main() {
	test_conflict_mark();
	test_parts();
	test_choices();
	test_newline_and_same();
	test_texts();
	test_ledger_snapshots();
	std::printf("%d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
