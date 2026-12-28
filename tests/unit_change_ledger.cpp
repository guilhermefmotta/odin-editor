// A workspace's change ledger (src/workspace/change_ledger): the files a workspace changed, with
// their baselines (the first change's), corrected by a tool result's content-before, forgotten one
// by one or by folder; which workspaces share a folder; a repository's status split into the
// workspace's own entries and the others (conflicts always shown); what a command changed from
// size / time snapshots and the paths another workspace changed meanwhile left out; the JSON kept.
#include "workspace/change_ledger.hpp"
#include "workspace/folder_snapshot.hpp"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <thread>

#include <algorithm>
#include <cstdio>
#include <memory>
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
	// a folder taken out of the workspace: its entries go, but those of a folder the workspace keeps inside it
	record(l, change("/dev/web/keep/k.txt", Base::Absent, "", 5));
	record(l, change("/dev/web/c.txt", Base::Absent, "", 5));
	CHECK(forget_under(l, "/dev/web", { "/dev/web/keep", "/elsewhere" }) == 2);
	CHECK(l.files.size() == 1 && l.files[0].path == "/dev/web/keep/k.txt");
	CHECK(forget_under(l, "") == 0);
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


// two windows write one ledger: each keeps the paths it changed, the rest as the disk has it
void test_merge() {
	using namespace ed::wsledger;
	auto entry = [](const char* path, int64_t last) {
		Entry e;
		e.path = path;
		e.base = Base::Absent;
		e.first = 1;
		e.last = last;
		return e;
	};
	Ledger base;
	base.files = { entry("/d/a", 1), entry("/d/b", 1), entry("/d/c", 1) };
	Ledger mine = base;
	mine.files[0].last = 5;                      // a changed here
	mine.files.erase(mine.files.begin() + 1);    // b forgotten here
	mine.files.push_back(entry("/d/m", 2));      // m new here
	Ledger disk = base;
	disk.files[2].last = 9;                      // c changed by the other window
	disk.files.push_back(entry("/d/o", 3));      // o new there
	disk.files[0].last = 7;                      // a changed there too: here wins (this window's write)
	const Ledger out = merge(base, mine, disk);
	CHECK(out.files.size() == 4);
	CHECK(out.find("/d/a") && out.find("/d/a")->last == 5);
	CHECK(!out.find("/d/b"));
	CHECK(out.find("/d/c") && out.find("/d/c")->last == 9);
	CHECK(out.find("/d/m") != nullptr);
	CHECK(out.find("/d/o") != nullptr);
	// sorted by path, as find needs it
	CHECK(std::is_sorted(out.files.begin(), out.files.end(), [](const Entry& x, const Entry& y) { return x.path < y.path; }));
	// gone from the disk (forgotten there) and not changed here: gone
	Ledger disk2 = base;
	disk2.files.erase(disk2.files.begin() + 2);
	CHECK(!merge(base, base, disk2).find("/d/c"));
	// nothing changed anywhere: the disk's
	CHECK(merge(base, base, base) == base);
}

// a shell command's changes in folders outside git: the look when it started against the one when it ended
void test_snapshot_compare() {
	using wssnap::Change;
	wssnap::Snapshot before, after;
	before.files = { { "/dev/notes/a.md", { 1000, 10 } }, { "/dev/notes/b.md", { 1000, 20 } }, { "/dev/notes/gone.md", { 1000, 5 } },
		{ "/dev/notes/late.md", { 5000, 7 } } };
	after.files = { { "/dev/notes/a.md", { 1000, 10 } }, { "/dev/notes/b.md", { 6000, 21 } }, { "/dev/notes/new.md", { 6000, 1 } },
		{ "/dev/notes/late.md", { 5000, 7 } } };
	// started at 4000: b changed, new made, gone deleted; late changed before the first look ran (at or after the start)
	const std::vector<wssnap::Found> found = wssnap::compare(before, after, 4000);
	CHECK(found.size() == 4);
	CHECK(found == std::vector<wssnap::Found>({ { "/dev/notes/b.md", Change::Changed }, { "/dev/notes/gone.md", Change::Deleted },
		{ "/dev/notes/late.md", Change::Changed }, { "/dev/notes/new.md", Change::Added } }));
	// the first look cut short: a file it did not see is "changed" only when its time says so (no baseline either way)
	before.complete = false;
	const std::vector<wssnap::Found> cut = wssnap::compare(before, after, 4000);
	CHECK(std::find(cut.begin(), cut.end(), wssnap::Found{ "/dev/notes/new.md", Change::Changed }) != cut.end());
	// the second look cut short: nothing reported deleted
	before.complete = true;
	after.complete = false;
	const std::vector<wssnap::Found> cut2 = wssnap::compare(before, after, 4000);
	CHECK(std::none_of(cut2.begin(), cut2.end(), [](const wssnap::Found& f) { return f.change == Change::Deleted; }));
}

// a look at real folders: the skipped folders and a repository inside left out, the limit
void test_snapshot_take() {
	namespace fs = std::filesystem;
	const fs::path dir = fs::temp_directory_path() / "odin-snapshot-test";
	std::error_code error;
	fs::remove_all(dir, error);
	auto put = [&](const fs::path& p, const char* text) {
		fs::create_directories(p.parent_path(), error);
		std::ofstream(p) << text;
	};
	put(dir / "notes" / "a.md", "a");
	put(dir / "notes" / "deep" / "x" / "b.md", "b");
	put(dir / "node_modules" / "pkg" / "i.js", "x");
	put(dir / "svc" / "main.go", "package main");
	const std::string root = fs::weakly_canonical(dir, error).generic_string();
	auto skip = [](std::string_view name) { return name == "node_modules"; };
	const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
	wssnap::Snapshot s = wssnap::take({ root }, { root + "/svc" }, skip, 100);
	CHECK(s.complete && s.files.size() == 2);
	CHECK(s.files.count(root + "/notes/a.md") && s.files.count(root + "/notes/deep/x/b.md"));
	CHECK(s.files.size() == 2 && s.files.begin()->second.size == 1);
	// a file's time is the system clock's (compared with a command's start)
	CHECK(s.files.size() == 2 && std::llabs(s.files.begin()->second.mtime - static_cast<long long>(now)) < 60 * 1000);
	// the same folder given twice (or one inside another): looked at once
	CHECK(wssnap::take({ root, root + "/notes" }, { root + "/svc" }, skip, 100).files.size() == 2);
	// the limit
	wssnap::Snapshot cut = wssnap::take({ root }, {}, skip, 1);
	CHECK(!cut.complete && cut.files.size() == 1);
	// a command's change found by comparing two looks
	const wssnap::Snapshot before = wssnap::take({ root }, { root + "/svc" }, skip, 100);
	std::this_thread::sleep_for(std::chrono::milliseconds(20));
	const auto start = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
	put(dir / "notes" / "deep" / "x" / "b.md", "bb");
	put(dir / "notes" / "c.md", "c");
	fs::remove(dir / "notes" / "a.md", error);
	const std::vector<wssnap::Found> found = wssnap::compare(before, wssnap::take({ root }, { root + "/svc" }, skip, 100), start);
	CHECK(found.size() == 3);
	CHECK(found.size() == 3 && found[0].change == wssnap::Change::Deleted && found[1].change == wssnap::Change::Added && found[2].change == wssnap::Change::Changed);
	fs::remove_all(dir, error);
}

// Windows paths (pure text: on every platform): one entry per file however a tool spelled it; covers,
// split and forget_under see them all (the ledger compares paths as core/path_key does)
void test_windows_paths() {
	Ledger l;
	CHECK(record(l, change("C:\\Dev\\Api\\a.txt", Base::Blob, "h1", 1)));
	CHECK(!record(l, change("c:/dev/api/a.txt", Base::Blob, "h2", 1))); // the same file, same time: nothing new
	CHECK(record(l, change("\\\\?\\C:\\DEV\\api\\a.txt", Base::Blob, "h3", 2))); // later: its time moves
	CHECK(l.files.size() == 1 && l.files[0].blob == "h1" && l.files[0].last == 2);
	CHECK(l.find("c:\\dev\\api\\A.TXT") != nullptr);
	CHECK(covers(l, "c:/dev/api") && covers(l, "C:\\DEV") && covers(l, "C:"));
	CHECK(!covers(l, "c:/dev/ap") && !covers(l, "D:/dev/api"));
	// git lists the repository's paths relative to "c:/dev/api": the entry is the workspace's own
	gitmodel::StatusEntry e;
	e.path = "a.txt";
	e.kind = gitmodel::EntryKind::Ordinary;
	e.worktree = 'M';
	CHECK(split("c:\\dev\\api\\", { e }, l).mine.size() == 1);
	CHECK(set_viewed(l, "C:/DEV/API/a.txt", "h:x", 5) && l.files[0].viewed == "h:x");
	CHECK(correct(l, "c:/dev/api/a.txt", "", Base::Blob, "z", false) == false); // no tool: not that call's
	// a merge keeps one entry for the file written two ways in two windows
	Ledger disk;
	record(disk, change("c:/dev/api/a.txt", Base::Blob, "h1", 1));
	record(disk, change("c:/dev/api/b.txt", Base::Blob, "h1", 1));
	const Ledger merged = merge(Ledger{}, l, disk);
	CHECK(merged.files.size() == 2);
	CHECK(forget_under(l, "c:\\dev") == 1 && l.files.empty());
	CHECK(forget(disk, "C:\\DEV\\API\\B.txt") && disk.files.size() == 1);
}

// two workspaces' commands at once on one folder: each file is claimed by one of them, the same answer
// whichever finishes first
void test_writer_of() {
	const std::vector<Span> running = { { "w1", 1000, 0, { "/dev" } }, { "w2", 5000, 0, { "/dev" } } };
	const std::vector<Span> w2_done = { { "w1", 1000, 0, { "/dev" } }, { "w2", 5000, 9000, { "/dev" } } };
	const std::vector<Span> both_done = { { "w1", 1000, 12000, { "/dev" } }, { "w2", 5000, 9000, { "/dev" } } };
	// written before w2 began: w1's (whoever finishes first)
	CHECK(writer_of("/dev/a.txt", 2000, running) == "w1" && writer_of("/dev/a.txt", 2000, both_done) == "w1");
	// written while both ran: the one started last (w2), the same answer at either end
	CHECK(writer_of("/dev/b.txt", 7000, w2_done) == "w2" && writer_of("/dev/b.txt", 7000, both_done) == "w2");
	// written after w2 ended (past its slack): w1's
	CHECK(writer_of("/dev/c.txt", 11000, both_done) == "w1");
	// outside every command's folders: nobody's; deleted (no time), two candidates naming none: not known
	CHECK(writer_of("/elsewhere/x", 7000, both_done).empty() && writer_of("/dev/b.txt", -1, both_done).empty());
	// the command line names the file: that command's, whichever started last
	std::vector<Span> named = both_done;
	named[0].command = "echo hi >> /dev/b.txt && echo x >> 'a.txt'";
	named[1].command = "make -C /dev";
	CHECK(writer_of("/dev/b.txt", 7000, named) == "w1" && writer_of("/dev/a.txt", 7000, named) == "w1");
	CHECK(writer_of("/dev/b.txt", -1, named) == "w1"); // deleted ("rm b.txt"): named
	CHECK(writer_of("/dev/ab.txt", 7000, named) == "w2"); // "b.txt" is not "ab.txt": no name, the latest
	named[1].command = "touch b.txt2";
	CHECK(writer_of("/dev/b.txt", 7000, named) == "w1");
	// Windows spellings of the folder
	CHECK(writer_of("c:/Dev/x.txt", 7000, { { "w3", 6000, 0, { "C:\\dev" } } }) == "w3");
}

// looks of folders shared by commands starting / ending within a moment
void test_looks() {
	wssnap::Looks looks;
	const std::string key = wssnap::look_key({ "/dev/a", "/dev/b" }, { "/dev/a/repo" });
	CHECK(key == wssnap::look_key({ "/dev/b/", "/dev/a" }, { "/dev/a/repo" })); // order and a trailing '/' do not matter
	CHECK(key != wssnap::look_key({ "/dev/a" }, {}));
	auto first = std::make_shared<wssnap::Look>(10'000);
	looks.add(key, first, 10'000);
	CHECK(looks.find(key, 9'000, 10'500) == first);           // a command starting 0.5 s after it began: shared
	CHECK(!looks.find(key, 10'100, 12'000));                   // begun before the window
	CHECK(!looks.find(key, 9'000, 10'500, true));              // being taken: not for an "after"
	first->set(wssnap::Snapshot{});
	CHECK(looks.find(key, 9'000, 10'500, true) == first && first->ready());
	CHECK(!looks.find("other", 0, 99'999));
	looks.ended(key, 10'200);
	CHECK(looks.last_end(key) == 10'200 && looks.last_end("other") == 0);
	CHECK(!looks.find(key, std::max<int64_t>(10'500 - 1'500, looks.last_end(key) + 1), 10'500)); // it misses that command's work
	looks.add(key, std::make_shared<wssnap::Look>(30'000), 30'000); // older ones forgotten
	CHECK(looks.size() == 1);
}

// every session that wrote a file is kept, the first one stays `session` (an older Odin reads it)
void test_writers() {
	Ledger l;
	Change a = change("/w/shared.txt", Base::Blob, "h0", 1000);
	a.session = "A1";
	a.bot = "maestro";
	a.tool = "t1";
	CHECK(record(l, a));
	const Entry* e = l.find("/w/shared.txt");
	CHECK(e && e->writers.size() == 1 && e->writers[0].session == "A1" && e->writers[0].bot == "maestro");
	// a second bot writes it: it joins, the baseline and the first session stay
	Change b = change("/w/shared.txt", Base::Blob, "other", 2000);
	b.session = "A2";
	b.bot = "fixo";
	b.tool = "t9";
	CHECK(record(l, b));
	e = l.find("/w/shared.txt");
	CHECK(e && e->session == "A1" && e->blob == "h0" && e->tool == "t1" && e->last == 2000);
	CHECK(e && e->writers.size() == 2 && e->writers[1].session == "A2" && e->writers[1].first == 2000 && e->writers[1].bot == "fixo");
	CHECK(writer_sessions(*e) == std::vector<std::string>({ "A1", "A2" }));
	CHECK(written_by(*e, "A2") && written_by(*e, "A1") && !written_by(*e, "A3") && !written_by(*e, ""));
	// the first one again: its own time moves, no third writer
	Change a2 = change("/w/shared.txt", Base::None, {}, 3000);
	a2.session = "A1";
	CHECK(record(l, a2));
	e = l.find("/w/shared.txt");
	CHECK(e && e->writers.size() == 2 && e->writers[0].last == 3000 && e->writers[1].last == 2000);
	// the same moment again by another session: still recorded as a writer
	Change c = change("/w/shared.txt", Base::None, {}, 3000);
	c.session = "A3";
	CHECK(record(l, c));
	CHECK(l.find("/w/shared.txt")->writers.size() == 3);
	// the editor's change (no session) adds no writer
	CHECK(record(l, change("/w/shared.txt", Base::None, {}, 4000, Origin::Editor)));
	CHECK(l.find("/w/shared.txt")->writers.size() == 3);
	// kept in the JSON and read back
	const auto back = parse(to_json(l).dump());
	CHECK(back && *back == l);
	// an older Odin's entry (no "writers"): its session is its only writer, the next one joins after it
	const auto old = parse(R"({"version":1,"files":[{"path":"/w/a.txt","origin":"ai","base":"absent","first":10,"last":20,"session":"S1"}]})");
	CHECK(old && old->find("/w/a.txt") && old->find("/w/a.txt")->writers.empty());
	CHECK(old && writer_sessions(*old->find("/w/a.txt")) == std::vector<std::string>({ "S1" }));
	Ledger o = *old;
	Change s2 = change("/w/a.txt", Base::None, {}, 30);
	s2.session = "S2";
	CHECK(record(o, s2));
	CHECK(writer_sessions(*o.find("/w/a.txt")) == std::vector<std::string>({ "S1", "S2" }));
	CHECK(o.find("/w/a.txt")->writers[0].first == 10 && o.find("/w/a.txt")->writers[0].last == 20);
	// the editor's own entry first, a bot after: the bot is a writer, `session` stays the editor's ("")
	Ledger m;
	CHECK(record(m, change("/w/m.txt", Base::Absent, {}, 5, Origin::Editor)));
	Change bot = change("/w/m.txt", Base::None, {}, 6);
	bot.session = "B1";
	CHECK(record(m, bot));
	CHECK(m.find("/w/m.txt")->session.empty() && writer_sessions(*m.find("/w/m.txt")) == std::vector<std::string>({ "B1" }));
}

int main() {
	test_writers();
	test_looks();
	test_writer_of();
	test_windows_paths();
	test_snapshot_compare();
	test_snapshot_take();
	test_merge();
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
