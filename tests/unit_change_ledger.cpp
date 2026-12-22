// A workspace's change ledger (src/workspace/change_ledger): the files a workspace changed, with
// their baselines (the first change's), corrected by a tool result's content-before, forgotten one
// by one or by folder; which workspaces share a folder; a repository's status split into the
// workspace's own entries and the others (conflicts always shown); what a command changed from
// size / time snapshots and the paths another workspace changed meanwhile left out; the JSON kept.
#include "workspace/change_ledger.hpp"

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
using namespace ed::wsledger;

Change change(std::string path, Base base, std::string blob, int64_t now, Origin origin = Origin::Ai, std::string tool = {}) {
	Change c;
	c.path = std::move(path);
	c.base = base;
	c.blob = std::move(blob);
	c.now = now;
	c.origin = origin;
	c.session = origin == Origin::Ai ? "s-1" : "";
	c.tool = std::move(tool);
	return c;
}

void test_record() {
	Ledger l;
	CHECK(record(l, change("/dev/web/b.txt", Base::Blob, "h1", 10)));
	CHECK(record(l, change("/dev/api/a.txt", Base::Absent, "", 20)));
	CHECK(!record(l, change("", Base::None, "", 1)));
	// sorted by path
	CHECK(l.files.size() == 2 && l.files[0].path == "/dev/api/a.txt" && l.files[1].path == "/dev/web/b.txt");
	// a second change keeps the first baseline, only the time moves
	CHECK(record(l, change("/dev/web/b.txt", Base::Blob, "h2", 30, Origin::Editor)));
	const Entry* b = l.find("/dev/web/b.txt");
	CHECK(b && b->blob == "h1" && b->first == 10 && b->last == 30 && b->origin == Origin::Ai && b->session == "s-1");
	CHECK(!record(l, change("/dev/web/b.txt", Base::Blob, "h3", 30))); // the same time: nothing new
	// a path in another form is the same path
	CHECK(record(l, change("/dev/web/b.txt/", Base::None, "", 40)) && l.files.size() == 2);
	CHECK(!l.find("/dev/none"));

	// the tool call's own result corrects the baseline read too late; another call's does not
	CHECK(record(l, change("/dev/api/c.txt", Base::Blob, "late", 50, Origin::Ai, "toolu_1")));
	CHECK(!correct(l, "/dev/api/c.txt", "toolu_2", Base::Blob, "x", false));
	CHECK(correct(l, "/dev/api/c.txt", "toolu_1", Base::Blob, "early", false));
	CHECK(l.find("/dev/api/c.txt")->blob == "early" && l.find("/dev/api/c.txt")->tool.empty());
	CHECK(!correct(l, "/dev/api/c.txt", "toolu_1", Base::Absent, "", false)); // once only
	CHECK(!correct(l, "/dev/api/c.txt", "", Base::Absent, "", false));
	CHECK(record(l, change("/dev/api/new.txt", Base::Blob, "read", 60, Origin::Ai, "toolu_3")));
	CHECK(correct(l, "/dev/api/new.txt", "toolu_3", Base::Absent, "ignored", false));
	CHECK(l.find("/dev/api/new.txt")->base == Base::Absent && l.find("/dev/api/new.txt")->blob.empty());

	// blobs in use
	const std::set<std::string> used = blobs(l);
	CHECK(used == std::set<std::string>({ "h1", "early" }));

	// covers: a path, a folder holding one ("dir/" of git's untracked folder), not a sibling with the same start
	CHECK(covers(l, "/dev/api/a.txt"));
	CHECK(covers(l, "/dev/api") && covers(l, "/dev/api/") && covers(l, "/dev"));
	CHECK(!covers(l, "/dev/ap") && !covers(l, "/dev/api/a.tx") && !covers(l, "/dev/other/") && !covers(l, ""));

	// forget one, then a folder
	CHECK(forget(l, "/dev/api/a.txt") && !forget(l, "/dev/api/a.txt"));
	CHECK(forget_under(l, "/dev/api") == 2);
	CHECK(l.files.size() == 1 && l.files[0].path == "/dev/web/b.txt");
	CHECK(forget_under(l, "/dev/we") == 0);
}

void test_back_to_baseline() {
	Entry e;
	e.base = Base::Absent;
	CHECK(back_to_baseline(e, false, ""));
	CHECK(!back_to_baseline(e, true, "x"));
	e.base = Base::Blob;
	e.blob = hash_text("hello\n");
	CHECK(back_to_baseline(e, true, hash_text("hello\n")));
	CHECK(!back_to_baseline(e, true, hash_text("hello!\n")));
	CHECK(!back_to_baseline(e, false, ""));
	e.base = Base::None;
	CHECK(!back_to_baseline(e, false, "") && !back_to_baseline(e, true, ""));
}

void test_hash() {
	CHECK(hash_text("a").size() == 32);
	CHECK(hash_text("a") == hash_text("a"));
	CHECK(hash_text("a") != hash_text("b"));
	CHECK(hash_text("") != hash_text(std::string(1, '\0')));
	CHECK(hash_text("ab") != hash_text("ba"));
	CHECK(keepable("text\n"));
	CHECK(!keepable(std::string("bin\0ary", 7)));
	CHECK(!keepable(std::string(kMaxBaseline + 1, 'x')));
	CHECK(keepable(std::string(kMaxBaseline, 'x')));
}

void test_sharing() {
	wslist::List list;
	const std::string a = wslist::add(list, { "/dev" }, 1);
	const std::string b = wslist::add(list, { "/dev" }, 2);
	const std::string c = wslist::add(list, { "/dev/api" }, 3); // inside the others
	const std::string d = wslist::add(list, { "/src/other" }, 4);
	const std::string e = wslist::add(list, { "/dev2" }, 5);   // a name that starts the same
	CHECK(shares_folder(list, a) && shares_folder(list, b) && shares_folder(list, c));
	CHECK(!shares_folder(list, d) && !shares_folder(list, e));
	CHECK(sharing(list, a) == std::vector<std::string>({ b, c }));
	CHECK(sharing(list, c) == std::vector<std::string>({ a, b }));
	CHECK(sharing(list, "nope").empty());
	// a workspace of several folders: any of them
	wslist::add_root(list, d, "/dev/web");
	CHECK(shares_folder(list, d) && sharing(list, a).size() == 3 && sharing(list, c).size() == 2);
}

void test_split() {
	Ledger l;
	record(l, change("/dev/api/a.txt", Base::Blob, "h", 1));
	record(l, change("/dev/api/new/x.txt", Base::Absent, "", 1));
	record(l, change("/dev/api/moved.txt", Base::Blob, "h", 1));
	auto entry = [](std::string path, gitmodel::EntryKind kind, char x, char y, std::string orig = {}) {
		gitmodel::StatusEntry e;
		e.path = std::move(path);
		e.kind = kind;
		e.index = x;
		e.worktree = y;
		e.orig_path = std::move(orig);
		return e;
	};
	using K = gitmodel::EntryKind;
	const std::vector<gitmodel::StatusEntry> entries = {
		entry("a.txt", K::Ordinary, '.', 'M'),
		entry("b.txt", K::Ordinary, 'M', '.'),            // another workspace's, staged
		entry("new/", K::Untracked, '?', '?'),             // an untracked folder holding one of ours
		entry("other/", K::Untracked, '?', '?'),
		entry("conflict.txt", K::Unmerged, 'U', 'U'),     // everyone's
		entry("renamed.txt", K::Renamed, 'R', '.', "moved.txt"),
	};
	const Split s = split("/dev/api", entries, l);
	CHECK(s.mine.size() == 4 && s.others.size() == 2);
	CHECK(s.mine[0].path == "a.txt" && s.mine[1].path == "new/" && s.mine[2].path == "conflict.txt" && s.mine[3].path == "renamed.txt");
	CHECK(s.others[0].path == "b.txt" && s.others[1].path == "other/");
	// the root with a trailing '/'
	CHECK(split("/dev/api/", entries, l).mine.size() == 4);
	// nothing recorded: everything is another's but conflicts
	CHECK(split("/dev/api", entries, Ledger{}).mine.size() == 1);
}

void test_commands() {
	Stamps before = { { "/d/a", { 1, 10 } }, { "/d/b", { 1, 10 } }, { "/d/c", { 1, 10 } } };
	Stamps after = { { "/d/a", { 1, 10 } }, { "/d/b", { 2, 10 } }, { "/d/n", { 3, 1 } } };
	const StampDiff d = diff(before, after);
	CHECK(d.changed == std::vector<std::string>({ "/d/b" }));
	CHECK(d.created == std::vector<std::string>({ "/d/n" }));
	CHECK(d.deleted == std::vector<std::string>({ "/d/c" }));
	CHECK(!d.empty() && diff(before, before).empty());
	// size alone moved
	CHECK(diff({ { "/x", { 5, 1 } } }, { { "/x", { 5, 2 } } }).changed.size() == 1);

	// another workspace's session edited /d/b during the command: not the command's
	Ledger other;
	record(other, change("/d/b", Base::Blob, "h", 150));
	Ledger old_other;
	record(old_other, change("/d/n", Base::Blob, "h", 50)); // before the command started: still the command's
	const std::vector<std::string> moved = { "/d/b", "/d/c", "/d/n" };
	CHECK(attribute(moved, 100, 200, { &other, &old_other }) == std::vector<std::string>({ "/d/c", "/d/n" }));
	CHECK(attribute(moved, 100, 200, {}) == moved);
	CHECK(attribute(moved, 100, 200, { nullptr }) == moved);
}

void test_lines() {
	CHECK(changes_line(0).empty());
	CHECK(changes_line(1) == "1 change");
	CHECK(changes_line(3) == "3 changes");
	for (Origin o : { Origin::Ai, Origin::Command, Origin::Editor, Origin::Claimed }) CHECK(origin_of(origin_name(o)) == o);
	CHECK(origin_of("weird") == Origin::Ai);
}

void test_persistence() {
	Ledger l;
	record(l, change("/dev/api/a.txt", Base::Blob, "h1", 1765960000000));
	record(l, change("/dev/api/new.txt", Base::Absent, "", 2, Origin::Editor));
	Change big = change("/dev/api/big.bin", Base::None, "", 3, Origin::Command);
	big.binary = true;
	record(l, big);
	record(l, change("/dev/api/p.txt", Base::Blob, "h2", 4, Origin::Ai, "toolu_9"));
	const std::string text = to_json(l).dump();
	const auto back = parse(text);
	CHECK(back && *back == l);
	CHECK(back && back->find("/dev/api/a.txt")->first == 1765960000000);
	// unreadable, not a ledger, entries without a path / duplicated / a blob base without its blob
	CHECK(!parse("not json"));
	CHECK(!parse(R"({"version":1})"));
	const auto odd = parse(R"({"files":[{"path":""},{"path":"/b","base":"blob"},{"path":"/a","base":"absent"},{"path":"/a","base":"blob","blob":"x"},7]})");
	CHECK(odd && odd->files.size() == 2 && odd->files[0].path == "/a" && odd->files[0].base == Base::Absent && odd->files[1].base == Base::None);
}

} // namespace

int main() {
	test_record();
	test_back_to_baseline();
	test_hash();
	test_sharing();
	test_split();
	test_commands();
	test_lines();
	test_persistence();
	std::printf("%d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
