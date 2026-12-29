// Automatic conflict resolution (src/workspace/conflict_auto): the auto-merge decision (already merged,
// clean, word-level, true conflict, B on top of A), the resolver bot's prompt (both intents, both diffs,
// the conflicting parts, both fixes needed), the verification of its result (markers, a side's change
// gone, unchanged), a failed attempt mapped back onto Compare Writers' parts, and the ledger's merge
// record in JSON.
#include "workspace/change_ledger.hpp"
#include "workspace/conflict_auto.hpp"

#include <cstdio>
#include <optional>
#include <string>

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
using namespace ed::wsauto;

const char* kBase = "one\ntwo\nthree\nfour\nfive\nsix\n";

void test_clean() {
	// A changed line 2, B (writing from the base: it never saw A's write) line 5: both kept
	const Plan p = decide(kBase, "one\nTWO\nthree\nfour\nfive\nsix\n", "one\ntwo\nthree\nfour\nFIVE\nsix\n");
	CHECK(p.outcome == Outcome::Clean);
	CHECK(p.result == "one\nTWO\nthree\nfour\nFIVE\nsix\n");
	CHECK(p.from_a == 1 && p.from_b == 1 && p.conflicts == 0);
	CHECK(!p.why.empty());
}

void test_already_merged() {
	// B edited on top of A's write (it holds A's change): nothing to write
	const std::string a = "one\nTWO\nthree\nfour\nfive\nsix\n", b = "one\nTWO\nthree\nfour\nFIVE\nsix\n";
	const Plan p = decide(kBase, a, b);
	CHECK(p.outcome == Outcome::AlreadyMerged);
	CHECK(p.result == b);
	// the same line edited twice in a row (B's edit started from A's write): B's on top, no conflict
	const std::string a2 = "one\ntwo\nthree // a\nfour\nfive\nsix\n", b2 = "one\ntwo\nthree // a // b\nfour\nfive\nsix\n";
	CHECK(decide(kBase, a2, b2).outcome == Outcome::Conflict); // content alone: both changed line 3
	const Plan seq = decide(kBase, a2, b2, a2);
	CHECK(seq.outcome == Outcome::AlreadyMerged);
	CHECK(seq.result == b2);
	// B started from A's write yet dropped A's change elsewhere (a stale whole-file write): put back
	const std::string a3 = "ONE\ntwo\nthree // a\nfour\nfive\nsix\n", b3 = "one\ntwo\nthree // a // b\nfour\nfive\nsix\n";
	const Plan back = decide(kBase, a3, b3, a3);
	CHECK(back.outcome == Outcome::Clean);
	CHECK(back.result == "ONE\ntwo\nthree // a // b\nfour\nfive\nsix\n");
	// the file is A's write
	CHECK(decide(kBase, a, a).outcome == Outcome::AlreadyMerged);
}

void test_words() {
	// one line, both changed different words of it: merged word by word
	const Plan p = decide("int x = 1; int y = 2;\n", "int x = 10; int y = 2;\n", "int x = 1; int y = 20;\n");
	CHECK(p.outcome == Outcome::Clean);
	CHECK(p.result == "int x = 10; int y = 20;\n");
	CHECK(p.words == 1);
}

void test_conflict() {
	const std::string a = "one\ntwo\nthree // by A\nfour\nfive\nsix\n", b = "one\ntwo\nthree // by B\nfour\nfive\nSIX\n";
	const Plan p = decide(kBase, a, b, std::string(kBase));
	CHECK(p.outcome == Outcome::Conflict);
	CHECK(p.conflicts == 1);
	CHECK(p.result.empty());
	CHECK(p.compare.parts.size() == 2);
	// CRLF files stay CRLF
	const Plan crlf = decide("a\r\nb\r\nc\r\nd\r\n", "A\r\nb\r\nc\r\nd\r\n", "a\r\nb\r\nc\r\nD\r\n");
	CHECK(crlf.outcome == Outcome::Clean);
	CHECK(crlf.result == "A\r\nb\r\nc\r\nD\r\n");
}

void test_prompt() {
	const std::string a = "one\ntwo\nthree // by A\nfour\nfive\nsix\n", b = "ONE\ntwo\nthree // by B\nfour\nfive\nsix\n";
	const Plan p = decide(kBase, a, b);
	const std::string s = prompt(p, "/w/src/x.c", "src/x.c", { "Fixo", "fix the null check", a }, { "Revi", "", b });
	CHECK(s.starts_with("[Odin conflict resolver]"));
	CHECK(s.find("BOTH fixes are needed") != std::string::npos);
	CHECK(s.find("File: /w/src/x.c") != std::string::npos);
	CHECK(s.find("A is Fixo. Its task: fix the null check") != std::string::npos);
	CHECK(s.find("B is Revi. Its task: (its task is not known)") != std::string::npos);
	CHECK(s.find("+three // by A") != std::string::npos); // A's diff
	CHECK(s.find("+ONE") != std::string::npos);           // B's diff
	CHECK(s.find("Conflict 1 (base line 3):") != std::string::npos);
	CHECK(s.find("A (Fixo):\n```\nthree // by A\n```\n") != std::string::npos);
	CHECK(s.find("B (Revi, the file now):\n```\nthree // by B\n```\n") != std::string::npos);
	CHECK(s.find("no conflict markers") != std::string::npos);
	CHECK(diff_text("a\n", "a\n") == "(no change)\n");
	CHECK(diff_text("a\nb\n", "a\nc\n") == "@@ base line 2 @@\n-b\n+c\n");
}

void test_verify() {
	const std::string a = "ONE\ntwo\nthree // by A\nfour\nfive\nsix\n", b = "one\ntwo\nthree // by B\nfour\nfive\nSIX\n";
	const Plan p = decide(kBase, a, b);
	CHECK(p.outcome == Outcome::Conflict);
	// both intents merged, A's and B's other changes kept
	CHECK(verify(p, b, "ONE\ntwo\nthree // by A // by B\nfour\nfive\nSIX\n").ok);
	// unchanged
	CHECK(!verify(p, b, b).ok);
	// markers left
	const Verdict m = verify(p, b, "ONE\ntwo\n<<<<<<< A\nthree // by A\n=======\nthree // by B\n>>>>>>> B\nfour\nfive\nSIX\n");
	CHECK(!m.ok && m.why.find("markers") != std::string::npos);
	// A's change at line 1 dropped
	const Verdict gone = verify(p, b, "one\ntwo\nthree // by A // by B\nfour\nfive\nSIX\n");
	CHECK(!gone.ok && gone.why.find("A's change at base line 1") != std::string::npos);
	// B's change at line 6 dropped
	CHECK(!verify(p, b, "ONE\ntwo\nthree // merged\nfour\nfive\nsix\n").ok);
	CHECK(has_markers(">>>>>>> theirs\n"));
	CHECK(!has_markers("a ======= b\n"));
}

void test_attempt() {
	const std::string a = "ONE\ntwo\nthree // by A\nfour\nfive\nsix\n", b = "one\ntwo\nthree // by B\nfour\nfive\nSIX\n";
	Plan p = decide(kBase, a, b);
	// the attempt merged the conflict (but dropped A's line 1: rejected); Compare Writers starts from it
	const int n = attempt_parts(p.compare, "one\ntwo\nthree // by A\nthree // by B\nfour\nfive\nSIX\n");
	CHECK(n == 1);
	int conflict = -1;
	for (size_t i = 0; i < p.compare.parts.size(); ++i)
		if (p.compare.parts[i].conflict) conflict = static_cast<int>(i);
	CHECK(conflict >= 0);
	CHECK(p.compare.parts[static_cast<size_t>(conflict)].choice == wsconflict::Choice::Edited);
	CHECK(p.compare.parts[static_cast<size_t>(conflict)].edited == "three // by A\nthree // by B");
	// the result: A's line 1 (a part only A changed), the attempt's conflict, B's line 6
	CHECK(p.compare.result() == "ONE\ntwo\nthree // by A\nthree // by B\nfour\nfive\nSIX\n");
	// an attempt with markers is not taken
	Plan q = decide(kBase, a, b);
	CHECK(attempt_parts(q.compare, "one\ntwo\n<<<<<<< A\nthree // by A\n=======\nthree // by B\n>>>>>>> B\nfour\nfive\nSIX\n") == 0);
	CHECK(merged_line("Fixo", "Revi", "a.c") == "Merged changes from Fixo and Revi in a.c (auto)");
}

void test_retries() {
	const std::string a = "ONE\ntwo\nthree // by A\nfour\nfive\nsix\n", b = "one\ntwo\nthree // by B\nfour\nfive\nSIX\n";
	const Plan p = decide(kBase, a, b);
	const std::string first = prompt(p, "/w/a.c", "a.c", { "Fixo", "fix the parser", a }, { "Revi", "review it", b });
	// nothing failed yet: the first message as it is
	CHECK(retry_prompt(first, {}, false) == first);
	// a retry by the same bot: told why its attempt was not accepted, still a resolver's message
	std::vector<Attempt> failed{ { "Maestro", "conflict markers are left in the file", "x" } };
	const std::string again = retry_prompt(first, failed, false);
	CHECK(again.starts_with("[Odin conflict resolver]"));
	CHECK(again.find("Your previous attempt was not accepted: conflict markers are left in the file") != std::string::npos);
	// another bot: every earlier attempt and why
	failed.push_back({ "Maestro", "A's change at base line 1 is gone", "" });
	const std::string other = retry_prompt(first, failed, true);
	CHECK(other.find("Another bot's attempts were not accepted") != std::string::npos);
	CHECK(other.find("- Maestro: A's change at base line 1 is gone") != std::string::npos);
	CHECK(attempts_line(failed) == "Maestro: conflict markers are left in the file; Maestro again: A's change at base line 1 is gone");
	CHECK(attempts_line({}).empty());
	// the best attempt: the one whose conflicting part can be told (markers and no file are worse), the latest of equals
	std::vector<Attempt> tries{ { "Maestro", "markers", "one\ntwo\n<<<<<<< A\nthree // by A\n=======\nthree // by B\n>>>>>>> B\nfour\nfive\nSIX\n" },
		{ "Maestro", "A's change gone", "one\ntwo\nthree // by A\nthree // by B\nfour\nfive\nSIX\n" }, { "Revi on Codex", "out of time", "" } };
	CHECK(best_attempt(p.compare, tries) == 1);
	CHECK(best_attempt(p.compare, { { "Maestro", "out of time", "" } }) == -1);
	CHECK(best_attempt(p.compare, { tries[0] }) == 0);
}

void test_ledger() {
	wsledger::Ledger l;
	wsledger::Change c;
	c.path = "/w/a.c";
	c.base = wsledger::Base::Blob;
	c.blob = "base";
	c.now = 100;
	c.session = "A1";
	CHECK(wsledger::record(l, c));
	c.session = "B2";
	c.now = 200;
	CHECK(wsledger::record(l, c));
	CHECK(wsledger::set_after(l, "/w/a.c", "A1", "ha"));
	CHECK(wsledger::set_before(l, "/w/a.c", "B2", "hb0"));
	CHECK(!wsledger::set_before(l, "/w/a.c", "B2", "hb0"));
	CHECK(wsledger::mark_conflict(l, "/w/a.c", "A1", "", 210));
	wsledger::Merge m;
	m.by = "auto";
	m.a = "A1";
	m.b = "B2";
	m.before = "hb";
	m.result = "hr";
	CHECK(wsledger::set_merge(l, "/w/a.c", m, "auto-merged", 300));
	const wsledger::Entry* e = l.find("/w/a.c");
	CHECK(e && !wsledger::open_conflict(*e));
	CHECK(e && e->merge.by == "auto" && e->resolution == "auto-merged");
	const std::set<std::string> blobs = wsledger::blobs(l);
	CHECK(blobs.count("hb") && blobs.count("hr") && blobs.count("hb0"));
	const std::optional<wsledger::Ledger> back = wsledger::parse(wsledger::to_json(l).dump());
	CHECK(back && *back == l);
	// undone: the merge record goes, the conflict is open again
	CHECK(wsledger::undo_merge(l, "/w/a.c", 400));
	e = l.find("/w/a.c");
	CHECK(e && e->merge.by.empty() && wsledger::open_conflict(*e));
}

} // namespace

int main() {
	test_clean();
	test_already_merged();
	test_words();
	test_conflict();
	test_prompt();
	test_verify();
	test_attempt();
	test_retries();
	test_ledger();
	std::printf("%d checks, %d failures\n", g_checks, g_failures);
	return g_failures ? 1 : 0;
}
