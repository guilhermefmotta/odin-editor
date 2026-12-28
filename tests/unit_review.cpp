// A workspace's review (src/workspace/review_model, the ledger's "viewed"): a hunk undone in a text
// (in the middle, at the start, at the end with and without a final newline, a new file, a text
// that moved on), the reviewed state reset by a later change or another content and kept in the
// JSON (an older file still read), the comments' places and their one message per session, the
// services and the filters of the list.
#include "workspace/change_ledger.hpp"
#include "workspace/review_model.hpp"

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

using namespace ed;
using namespace ed::wsreview;
namespace dm = ed::diffmodel;

std::optional<std::string> revert(const std::string& text, const std::string& diff_text, int hunk) {
	return revert_hunk(text, dm::parse(diff_text), hunk);
}

void test_revert_hunk() {
	// two hunks: line 2 changed, line 9 changed
	const std::string base = "a\nb\nc\nd\ne\nf\ng\nh\ni\nj\n";
	const std::string now = "a\nB\nc\nd\ne\nf\ng\nh\nI\nj\n";
	const std::string diff =
		"diff --git a/f b/f\n--- a/f\n+++ b/f\n"
		"@@ -1,5 +1,5 @@\n a\n-b\n+B\n c\n d\n e\n"
		"@@ -6,5 +6,5 @@\n f\n g\n h\n-i\n+I\n j\n";
	CHECK(revert(now, diff, 0) == std::optional<std::string>("a\nb\nc\nd\ne\nf\ng\nh\nI\nj\n"));
	CHECK(revert(now, diff, 1) == std::optional<std::string>("a\nB\nc\nd\ne\nf\ng\nh\ni\nj\n"));
	// both, one after the other (the second hunk's lines did not move)
	CHECK(revert(*revert(now, diff, 1), diff, 0) == std::optional<std::string>(base));
	// the text moved on: refused
	CHECK(!revert("a\nX\nc\nd\ne\nf\ng\nh\nI\nj\n", diff, 0));
	CHECK(!revert(now, diff, 2));
	CHECK(!revert(now, diff, -1));

	// lines added at the end, the file had no final newline before
	{
		const std::string d = "--- a/f\n+++ b/f\n@@ -1,2 +1,3 @@\n x\n-y\n\\ No newline at end of file\n+y\n+z\n";
		CHECK(revert("x\ny\nz\n", d, 0) == std::optional<std::string>("x\ny"));
	}
	// the final newline removed
	{
		const std::string d = "--- a/f\n+++ b/f\n@@ -1,2 +1,2 @@\n x\n-y\n+y\n\\ No newline at end of file\n";
		CHECK(revert("x\ny", d, 0) == std::optional<std::string>("x\ny\n"));
		CHECK(!revert("x\ny\n", d, 0)); // not the text the diff was made of
	}
	// a line inserted at the very start ("+1" after a "-0,0" old side)
	{
		const std::string d = "--- a/f\n+++ b/f\n@@ -0,0 +1 @@\n+first\n";
		CHECK(revert("first\n", d, 0) == std::optional<std::string>(""));
		const std::string d2 = "--- a/f\n+++ b/f\n@@ -1,2 +1,3 @@\n+new\n one\n two\n";
		CHECK(revert("new\none\ntwo\n", d2, 0) == std::optional<std::string>("one\ntwo\n"));
	}
	// lines deleted ("+3,0": after line 3 of the text now)
	{
		const std::string d = "--- a/f\n+++ b/f\n@@ -4,2 +3,0 @@\n-gone1\n-gone2\n";
		CHECK(revert("a\nb\nc\nd\n", d, 0) == std::optional<std::string>("a\nb\nc\ngone1\ngone2\nd\n"));
	}
	// a new file: all of it added
	{
		const std::string d = "--- /dev/null\n+++ b/f\n@@ -0,0 +1,2 @@\n+one\n+two\n";
		CHECK(revert("one\ntwo\n", d, 0) == std::optional<std::string>(""));
	}
	// CRLF lines stay as they are
	{
		const std::string d = "--- a/f\n+++ b/f\n@@ -1,2 +1,2 @@\n a\r\n-b\r\n+B\r\n";
		CHECK(revert("a\r\nB\r\n", d, 0) == std::optional<std::string>("a\r\nb\r\n"));
	}
}

void test_viewed() {
	using namespace ed::wsledger;
	Ledger l;
	Change c;
	c.path = "/dev/api/a.ts";
	c.base = Base::Blob;
	c.blob = "h1";
	c.now = 100;
	c.session = "s-1";
	CHECK(record(l, c));
	const std::string s1 = stamp_of(true, "aaa");
	CHECK(s1 == "h:aaa");
	CHECK(stamp_of(false, "aaa") == "absent");
	CHECK(stamp_of(true, "", 5, 7) == "m:5:7");
	CHECK(!is_viewed(*l.find("/dev/api/a.ts"), s1));
	CHECK(set_viewed(l, "/dev/api/a.ts", s1, 200));
	CHECK(!set_viewed(l, "/dev/api/a.ts", s1, 210)); // already
	CHECK(!set_viewed(l, "/dev/api/none.ts", s1, 200));
	CHECK(is_viewed(*l.find("/dev/api/a.ts"), s1));
	// another content (changed outside Odin): not viewed any more, the mark itself stays
	CHECK(!is_viewed(*l.find("/dev/api/a.ts"), stamp_of(true, "bbb")));
	CHECK(is_viewed(*l.find("/dev/api/a.ts"), s1));
	// kept in the JSON, read back
	{
		const auto back = parse(to_json(l).dump());
		CHECK(back && back->files.size() == 1 && back->files[0].viewed == s1 && back->files[0].viewed_at == 200);
		CHECK(back && is_viewed(back->files[0], s1));
	}
	// an older ledger (no "viewed"): read as not viewed
	{
		const auto old = parse(R"({"version":1,"files":[{"path":"/dev/x","origin":"ai","base":"absent","first":1,"last":2}]})");
		CHECK(old && old->files.size() == 1 && old->files[0].viewed.empty() && !is_viewed(old->files[0], "absent"));
	}
	// a change recorded after it: to review again (even back to the same content)
	c.now = 300;
	CHECK(record(l, c));
	CHECK(l.find("/dev/api/a.ts")->viewed.empty());
	CHECK(!is_viewed(*l.find("/dev/api/a.ts"), s1));
	// a change recorded before the mark (a late event) does not reset it
	CHECK(set_viewed(l, "/dev/api/a.ts", s1, 400));
	c.now = 350;
	record(l, c);
	CHECK(is_viewed(*l.find("/dev/api/a.ts"), s1));
	CHECK(clear_viewed(l, "/dev/api/a.ts"));
	CHECK(!clear_viewed(l, "/dev/api/a.ts"));
	CHECK(!is_viewed(*l.find("/dev/api/a.ts"), s1));
	// restore: an entry put back as it was (an undone revert)
	Entry e = *l.find("/dev/api/a.ts");
	CHECK(forget(l, "/dev/api/a.ts"));
	CHECK(restore(l, e));
	CHECK(!restore(l, e));
	CHECK(l.find("/dev/api/a.ts") && *l.find("/dev/api/a.ts") == e);
}

void test_comments() {
	const std::string diff =
		"diff --git a/f b/f\n--- a/f\n+++ b/f\n"
		"@@ -10,4 +10,4 @@\n ctx\n-old\n+new\n+more\n tail\n";
	const dm::Diff d = dm::parse(diff);
	// lines: 0 diff, 1 ---, 2 +++, 3 @@, 4 ctx, 5 -old, 6 +new, 7 +more, 8 tail
	Comment c = comment_on(d, 5, 7);
	c.rel = "api/src/a.ts";
	c.text = "Rename this.";
	CHECK(c.from == 11 && c.to == 12);
	CHECK(c.old_from == 11 && c.old_to == 11);
	CHECK(c.lines.size() == 3 && c.lines[0] == "-old" && c.lines[1] == "+new" && c.lines[2] == "+more");
	CHECK(where(c) == "api/src/a.ts:11-12");
	CHECK(c.anchor == 7);
	// one line
	Comment one = comment_on(d, 6, 6);
	one.rel = "x.ts";
	CHECK(where(one) == "x.ts:11");
	// removed lines only
	Comment gone = comment_on(d, 5, 5);
	gone.rel = "x.ts";
	CHECK(gone.from == 0 && where(gone) == "x.ts (removed line 11 of the original)");
	// a hunk header: the whole hunk
	Comment whole = comment_on(d, 3, 3);
	CHECK(whole.lines.size() == 5 && whole.from == 10 && whole.to == 13);

	// one message: places, quoted lines, the texts, in order
	Comment c2 = one;
	c2.text = "Why?";
	const std::string m = message({ c, c2 }, "Work");
	CHECK(m.find("left 2 comments (workspace Work)") != std::string::npos);
	CHECK(m.find("1. api/src/a.ts:11-12\n```diff\n-old\n+new\n+more\n```\nRename this.\n") != std::string::npos);
	CHECK(m.find("2. x.ts:11\n```diff\n+new\n```\nWhy?\n") != std::string::npos);
	CHECK(m.find("1.") < m.find("2."));
	CHECK(message({}, "w").empty());
	CHECK(message({ c }, "").find("One comment:") != std::string::npos);

	// by session: each its own, the ones with none to the fallback, in order of their first one
	Comment a = c, b = c2, e = c, f = c2;
	a.session = "s-2";
	b.session = "";
	e.session = "s-1";
	f.session = "s-2";
	const auto groups = by_session({ a, b, e, f }, "front");
	CHECK(groups.size() == 3);
	CHECK(groups[0].first == "s-2" && groups[0].second.size() == 2);
	CHECK(groups[1].first == "front" && groups[1].second.size() == 1);
	CHECK(groups[2].first == "s-1" && groups[2].second.size() == 1);
}

void test_places_and_filters() {
	const std::vector<std::string> one = { "/home/u/dev" };
	Place p = place_of("/home/u/dev/api/src/a.ts", one);
	CHECK(p.service == "api" && p.rel == "api/src/a.ts" && p.root == "/home/u/dev");
	p = place_of("/home/u/dev/README.md", one);
	CHECK(p.service == "dev" && p.rel == "README.md");
	p = place_of("/elsewhere/x.txt", one);
	CHECK(p.root.empty() && p.rel == "/elsewhere/x.txt");
	const std::vector<std::string> two = { "/home/u/dev/api", "/home/u/dev/web" };
	p = place_of("/home/u/dev/web/index.js", two);
	CHECK(p.service == "web" && p.rel == "web/index.js");
	// the deepest root wins
	p = place_of("/home/u/dev/api/x.go", { "/home/u/dev", "/home/u/dev/api" });
	CHECK(p.service == "api" && p.rel == "api/x.go");
	CHECK(progress(3, 10) == "3/10 reviewed");

	using wsledger::Origin;
	wsledger::Entry ai, cmd, me, claimed;
	ai.origin = Origin::Ai;
	ai.session = "s-1";
	cmd.origin = Origin::Command;
	cmd.session = "s-2";
	me.origin = Origin::Editor;
	claimed.origin = Origin::Claimed;
	Filter f;
	CHECK(!f.active() && matches(ai, "api/a.ts", f) && matches(me, "x", f));
	f.who = Who::Bots;
	CHECK(f.active() && matches(ai, "a", f) && !matches(cmd, "a", f) && !matches(me, "a", f));
	f.who = Who::Commands;
	CHECK(!matches(ai, "a", f) && matches(cmd, "a", f));
	f.who = Who::Me;
	CHECK(matches(me, "a", f) && matches(claimed, "a", f) && !matches(ai, "a", f));
	f.who = Who::Session;
	f.session = "s-2";
	CHECK(matches(cmd, "a", f) && !matches(ai, "a", f));
	// a file two bots wrote: each one's filter shows it
	ai.writers = { { "s-1", "maestro", 1, 2, {} }, { "s-3", "fixo", 3, 4, {} } };
	f.session = "s-3";
	CHECK(matches(ai, "a", f) && !matches(cmd, "a", f));
	f = Filter{};
	f.text = "API  src";
	CHECK(matches(ai, "api/src/a.ts", f) && !matches(ai, "web/src/a.ts", f) && !matches(ai, "api/lib/a.ts", f));
}

} // namespace


// workspaces sharing a file: a revert puts back only this workspace's changes
void test_shared_revert() {
	const std::string orig = "1\n2\n3\n4\n5\n6\n7\n8\n9\n10\n11\n12\n";
	const std::string w1 = "1\nTWO\n3\n4\n5\n6\n7\n8\n9\n10\n11\n12\n";       // W1 changed line 2 (first)
	const std::string both = "1\nTWO\n3\n4\n5\n6\n7\n8\n9\nTEN\n11\n12\n";    // then W2 line 10
	// combine: the two edits of a base lined up
	{
		const Combined c = combine(w1, orig, both, true);
		CHECK(c.conflicts == 0);
		CHECK(c.text == "1\n2\n3\n4\n5\n6\n7\n8\n9\nTEN\n11\n12\n");
		CHECK(c.theirs_kept);
		// the final newline is a change of the last line
		CHECK(combine("a\nx\nb\n", "a\nx\nb", "A\nx\nb\n", true).text == "A\nx\nb");
		// CRLF kept as it is
		CHECK(combine("a\r\nb\r\n", "a\r\nB\r\n", "a\r\nb\r\nc\r\n", true).conflicts == 1); // next to each other: a conflict
		CHECK(combine("a\r\nb\r\nc\r\nd\r\n", "A\r\nb\r\nc\r\nd\r\n", "a\r\nb\r\nc\r\nD\r\n", true).text == "A\r\nb\r\nc\r\nD\r\n");
		// the same change on both sides: no conflict
		CHECK(combine("a\n", "b\n", "b\n", true).conflicts == 0);
	}
	// W1 reverts its file: W2's line 10 stays, W1's line 2 goes back
	{
		const SharedRevert r = revert_shared(both, orig, { { "Workspace 2", w1, true } });
		CHECK(r.text == "1\n2\n3\n4\n5\n6\n7\n8\n9\nTEN\n11\n12\n");
		CHECK(r.any);
		CHECK(!r.whole);
		CHECK(r.kept == std::vector<std::string>{ "Workspace 2" });
		CHECK(r.refused.empty());
	}
	// no other workspace: a plain revert
	{
		const SharedRevert r = revert_shared(both, orig, {});
		CHECK(r.text == orig);
		CHECK(r.whole);
	}
	// both changed line 2 (W2 after W1): that part is refused, the rest reverted
	{
		const std::string w1b = "1\nTWO\n3\n4\n5\n6\n7\n8\n9\n10\n11\nTWELVE\n";
		const std::string nowb = "1\nTWO!\n3\n4\n5\n6\n7\n8\n9\n10\n11\nTWELVE\n";
		const SharedRevert r = revert_shared(nowb, orig, { { "Workspace 2", w1b, true } });
		CHECK(r.text == "1\nTWO!\n3\n4\n5\n6\n7\n8\n9\n10\n11\n12\n");
		CHECK(r.refused == std::vector<std::string>{ "Workspace 2" });
		CHECK(r.any);
		CHECK(!r.whole);
	}
	// a hunk that is all W2's: reverting it changes nothing (refused by the caller)
	{
		const std::string target = w1; // `both` with the line-10 hunk undone
		const SharedRevert r = revert_shared(both, target, { { "Workspace 2", w1, true } });
		CHECK(!r.any);
		CHECK(!r.whole);
	}
	// a hunk that is W1's own: reverted whole
	{
		const std::string target = "1\n2\n3\n4\n5\n6\n7\n8\n9\nTEN\n11\n12\n";
		const SharedRevert r = revert_shared(both, target, { { "Workspace 2", w1, true } });
		CHECK(r.whole);
		CHECK(r.text == target);
	}
	// another workspace's baseline not known: nothing reverted
	{
		const SharedRevert r = revert_shared(both, orig, { { "Workspace 2", std::nullopt, false } });
		CHECK(!r.any);
		CHECK(r.refused == std::vector<std::string>{ "Workspace 2" });
	}
	// it created the file (no baseline): every line is its own
	{
		const SharedRevert r = revert_shared(both, orig, { { "Workspace 2", std::nullopt, true } });
		CHECK(!r.any);
		CHECK(r.refused == std::vector<std::string>{ "Workspace 2" });
	}
	// the sibling's baseline after the revert: W1's change taken out of it, its own view intact
	{
		const std::string after = "1\n2\n3\n4\n5\n6\n7\n8\n9\nTEN\n11\n12\n";
		CHECK(rebase(w1, both, after) == orig);
		// a sibling that began before (its baseline older): unchanged
		CHECK(rebase(orig, both, after) == orig);
	}
	// in time: a workspace whose last change came before this one's first is in its baseline already
	{
		wsledger::Entry mine, other;
		mine.first = 100;
		mine.last = 200;
		other.first = 10;
		other.last = 50;
		CHECK(!overlaps_in_time(mine, other));
		other.last = 150;
		CHECK(overlaps_in_time(mine, other));
		other.first = other.last = 300;
		CHECK(overlaps_in_time(mine, other));
	}
}

// W1's review of a file W2 changed after it: the hunk that is W2's change is W2's (dimmed, not counted,
// never reverted from W1), W1's own hunk is W1's; consistent with revert_shared
void test_hunk_owners() {
	const std::string w1 = "1\nTWO\n3\n4\n5\n6\n7\n8\n9\n10\n11\n12\n";   // W1 changed line 2 (W2's baseline)
	const std::string now = "1\nTWO\n3\n4\n5\n6\n7\n8\n9\nTEN\n11\n12\n"; // then W2 line 10
	// W1's diff: its baseline (the original) -> now
	const diffmodel::Diff diff = diffmodel::parse(
		"diff --git a/f b/f\n--- a/f\n+++ b/f\n"
		"@@ -1,5 +1,5 @@\n 1\n-2\n+TWO\n 3\n 4\n 5\n"
		"@@ -7,6 +7,6 @@\n 7\n 8\n 9\n-10\n+TEN\n 11\n 12\n");
	CHECK(diff.hunks.size() == 2);
	const std::vector<std::string> owners = hunk_owners(now, diff, { { "Workspace 2", w1, true } });
	CHECK(owners == std::vector<std::string>({ "", "Workspace 2" }));
	// no other workspace (or one that changed it before W1 began): every hunk W1's
	CHECK(hunk_owners(now, diff, {}) == std::vector<std::string>({ "", "" }));
	// W2's change not known (no baseline kept): nothing is said to be its (refused on revert, counted here)
	CHECK(hunk_owners(now, diff, { { "Workspace 2", std::nullopt, false } }) == std::vector<std::string>({ "", "" }));
	// both changed line 2 (W2 again after W1): the hunk is shared, not W2's alone
	const std::string now2 = "1\nTWO!\n3\n4\n5\n6\n7\n8\n9\nTEN\n11\n12\n";
	const diffmodel::Diff diff2 = diffmodel::parse(
		"diff --git a/f b/f\n--- a/f\n+++ b/f\n"
		"@@ -1,5 +1,5 @@\n 1\n-2\n+TWO!\n 3\n 4\n 5\n"
		"@@ -7,6 +7,6 @@\n 7\n 8\n 9\n-10\n+TEN\n 11\n 12\n");
	CHECK(hunk_owners(now2, diff2, { { "Workspace 2", w1, true } }) == std::vector<std::string>({ "", "Workspace 2" }));
}

int main() {
	test_hunk_owners();
	test_revert_hunk();
	test_shared_revert();
	test_viewed();
	test_comments();
	test_places_and_filters();
	std::printf("%d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
