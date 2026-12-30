// WORKSPACES (src/workspace/workspace_list): the workspaces of a window. Default names
// "Workspace N" (the smallest N free), renames, adding / removing workspaces and folders, which
// workspace a session belongs to (its own, its folder's, the active one for older records), the
// session tabs of each, the row's lines, workspaces.json read back, and the name a .ced-workspace
// file keeps.
#include "core/file_lock.hpp"
#include "core/path_key.hpp"
#include "workspace/workspace_list.hpp"
#include "workspace/workspace_roots.hpp"

#include <cstdio>
#include <ctime>
#include "core/files.hpp"
#include <optional>
#include <filesystem>
#include <fstream>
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
using Strings = std::vector<std::string>;

void test_names() {
	CHECK(wslist::default_name({}) == "Workspace 1");
	CHECK(wslist::default_name({ "Workspace 1", "Workspace 2" }) == "Workspace 3");
	CHECK(wslist::default_name({ "Workspace 1", "Workspace 3" }) == "Workspace 2");
	CHECK(wslist::default_name({ "Workspace 2", "Payments" }) == "Workspace 1");
	CHECK(wslist::default_number("Workspace 12") == 12);
	CHECK(wslist::default_number("Workspace 0") == 0 && wslist::default_number("Workspace 01") == 0);
	CHECK(wslist::default_number("Workspace x") == 0 && wslist::default_number("Payments") == 0 && wslist::default_number("Workspace ") == 0);
	CHECK(wslist::clean_name("  Payments\tAPI \n") == "Payments API");
	CHECK(wslist::clean_name("   ").empty());
	CHECK(wslist::clean_name(std::string(100, 'x')).size() == 60);
	// cut on a character, never inside one
	std::string accents;
	for (int i = 0; i < 40; ++i) accents += "\xC3\xA9"; // é
	const std::string cut = wslist::clean_name(accents);
	CHECK(cut.size() == 60 && (static_cast<unsigned char>(cut.back()) & 0xC0) == 0x80);
}

void test_list_ops() {
	wslist::List list;
	const std::string a = wslist::add(list, { "/src/api/" }, 1000);
	const std::string b = wslist::add(list, { "/src/web", "/src/web", "/docs" }, 1000);
	const std::string c = wslist::add(list, {}, 1000);
	CHECK(a != b && b != c && a != c && a.starts_with("w"));
	CHECK(list.find(a)->name == "Workspace 1" && list.find(b)->name == "Workspace 2" && list.find(c)->name == "Workspace 3");
	CHECK(list.find(a)->roots == Strings{ "/src/api" });               // trailing '/' out
	CHECK((list.find(b)->roots == Strings{ "/src/web", "/docs" }));    // twice: once
	CHECK(list.active.empty());                                        // add never switches
	list.active = b;

	// the smallest free N: Workspace 1 closed, the next one made is "Workspace 1" again
	CHECK(wslist::remove(list, a));
	CHECK(list.active == b);
	const std::string d = wslist::add(list, { "/x" }, 2000);
	CHECK(list.find(d)->name == "Workspace 1");

	// rename; "" gives a default name back (its own when still free)
	CHECK(wslist::rename(list, b, "  Payments  "));
	CHECK(list.find(b)->name == "Payments" && list.find(b)->custom);
	CHECK(wslist::rename(list, b, ""));
	CHECK(!list.find(b)->custom && list.find(b)->name == "Workspace 2");
	CHECK(wslist::rename(list, c, "Workspace 1")); // the user may type a default-looking name
	CHECK(wslist::rename(list, c, ""));
	CHECK(list.find(c)->name == "Workspace 3"); // "Workspace 1" is another's: the smallest free one
	CHECK(!wslist::rename(list, "nope", "x"));

	// folders
	CHECK(wslist::add_root(list, d, "/y"));
	CHECK(!wslist::add_root(list, d, "/y/"));
	CHECK((list.find(d)->roots == Strings{ "/x", "/y" }));
	CHECK(wslist::remove_root(list, d, 0));
	CHECK(!wslist::remove_root(list, d, 0)); // its last folder stays
	CHECK(list.find(d)->roots == Strings{ "/y" });

	// the active one closed: the next (else the previous) becomes active; none left: ""
	list.active = d; // the last one
	CHECK(wslist::remove(list, d));
	CHECK(!list.active.empty() && list.find(list.active));
	while (!list.items.empty()) wslist::remove(list, list.items.front().id);
	CHECK(list.active.empty());
	CHECK(!wslist::remove(list, "nope"));
}

void test_paths() {
	CHECK(wslist::path_in("/src/api", "/src/api"));
	CHECK(wslist::path_in("/src/api", "/src/api/lib/x"));
	CHECK(wslist::path_in("/src/api/", "/src/api/lib"));
	CHECK(!wslist::path_in("/src/api", "/src/apis"));
	CHECK(!wslist::path_in("/src/api", "/src"));
	CHECK(wslist::path_in("/", "/anything"));
	CHECK(wslist::path_in("C:\\work", "C:/work/x"));
	CHECK(wslist::same_roots({ "/a/", "/b" }, { "/a", "/b" }));
	CHECK(!wslist::same_roots({ "/a", "/b" }, { "/b", "/a" }));
	// Windows paths: separators, a trailing one and case never matter (the folder dialog's "C:\\dev",
	// VS Code's and the engines' "c:/dev" or "c:\\dev\\")
	CHECK(wslist::path_in("C:/dev/pro-ia", "c:\\dev\\pro-ia"));
	CHECK(wslist::path_in("C:/dev/pro-ia", "c:\\DEV\\Pro-IA\\backend"));
	CHECK(wslist::path_in("c:\\dev\\pro-ia\\", "C:/dev/pro-ia/src"));
	CHECK(wslist::path_in("C:/", "c:/anything"));
	CHECK(!wslist::path_in("C:/dev/pro-ia", "c:/dev/pro-ia2"));
	CHECK(!wslist::path_in("C:/dev/pro-ia", "D:/dev/pro-ia"));
	CHECK(wslist::path_in("//server/share/x", "//SERVER/share/x/y"));
	CHECK(wslist::same_path("C:\\dev\\x\\", "c:/dev/x"));
	CHECK(wslist::same_roots({ "C:/dev/a", "C:/dev/b" }, { "c:\\dev\\a", "c:/DEV/b/" }));
#if !defined(_WIN32) && !defined(__APPLE__)
	CHECK(!wslist::path_in("/src/Api", "/src/api/x")); // a case-sensitive file system: other folders
#endif
	// a Windows session's folder in a workspace written another way: the workspace's own
	{
		wslist::List list;
		const std::string pro = wslist::add(list, { "C:/dev/pro-ia" }, 1);
		const std::string other = wslist::add(list, { "C:/dev/other" }, 1);
		list.active = other;
		const wslist::Assignment a = wslist::assign(list, "", "c:\\dev\\pro-ia\\api", "c:\\dev\\pro-ia");
		CHECK(a.id == pro && a.why == wslist::Why::Folder);
		CHECK(wslist::with_roots(list, { "c:\\dev\\pro-ia" }) == pro);
		CHECK(!wslist::add_root(list, pro, "c:\\DEV\\pro-ia\\")); // already there
		CHECK(wslist::owner_of(list, "", "c:/dev/pro-ia", [&](const wslist::Entry& e) {
			return e.id == pro ? std::vector<std::string>{ "C:\\dev\\pro-ia" } : std::vector<std::string>{};
		}) == pro);
	}
}

void test_assignment() {
	wslist::List list;
	const std::string api = wslist::add(list, { "/src/api" }, 1);
	const std::string mono = wslist::add(list, { "/src/mono" }, 1);
	const std::string lib = wslist::add(list, { "/src/mono/packages/lib" }, 1);
	const std::string empty = wslist::add(list, {}, 1);
	list.active = api;

	// the deepest folder holding it
	CHECK(wslist::owner_of(list, "/src/mono/packages/lib/src", "") == lib);
	CHECK(wslist::owner_of(list, "/src/mono/apps/web", "") == mono);
	CHECK(wslist::owner_of(list, "/elsewhere", "").empty());
	// a project of a monorepo: the repository one of its folders is in
	const wslist::ReposOf repos = [](const wslist::Entry& e) {
		return e.roots == Strings{ "/src/api" } ? Strings{ "/src" } : Strings{};
	};
	CHECK(wslist::owner_of(list, "/src/tools", "/src", repos) == api);
	CHECK(wslist::owner_of(list, "/src/tools", "/other", repos).empty());
	// a tie: the active one
	const std::string api2 = wslist::add(list, { "/src/api" }, 1);
	CHECK(wslist::owner_of(list, "/src/api/x", "") == api);
	list.active = api2;
	CHECK(wslist::owner_of(list, "/src/api/x", "") == api2);
	CHECK(wslist::with_roots(list, { "/src/api" }) == api2);
	list.active = api;
	CHECK(wslist::with_roots(list, { "/src/api/" }) == api);
	CHECK(wslist::with_roots(list, { "/nope" }).empty());
	// `odin /src/api` with neither shown: the one used last (not the first of the list)
	list.active = mono;
	list.find(api)->used = 100;
	list.find(api2)->used = 200;
	CHECK(wslist::with_roots(list, { "/src/api" }) == api2);
	list.find(api)->used = 300;
	CHECK(wslist::with_roots(list, { "/src/api" }) == api);
	{ // kept in workspaces.json
		const auto back = wslist::parse(wslist::to_json(list).dump());
		CHECK(back && back->find(api)->used == 300 && back->find(mono)->used == 0);
	}
	list.find(api)->used = list.find(api2)->used = 0;
	list.active = api;

	// a record that names its workspace: that one, while it exists
	auto as = wslist::assign(list, mono, "/src/api/x", "");
	CHECK(as.id == mono && as.why == wslist::Why::Named);
	// an older record (no workspace): its folder's
	as = wslist::assign(list, "", "/src/mono/packages/lib", "");
	CHECK(as.id == lib && as.why == wslist::Why::Folder);
	// its workspace was closed: its folder's again
	as = wslist::assign(list, "w-gone", "/src/mono/x", "");
	CHECK(as.id == mono && as.why == wslist::Why::Folder);
	// from nowhere the workspaces know: the active one
	as = wslist::assign(list, "", "/far/away", "/far");
	CHECK(as.id == api && as.why == wslist::Why::Active);
	list.active = empty;
	CHECK(wslist::assign(list, "", "/far/away", "").id == empty);
}

void test_sessions() {
	wslist::List list;
	const std::string a = wslist::add(list, { "/a" }, 1);
	const std::string b = wslist::add(list, { "/b" }, 1);
	wslist::add_session(list, a, "k1");
	wslist::add_session(list, a, "k2");
	wslist::add_session(list, a, "k1"); // again: last, once
	CHECK((list.find(a)->sessions == Strings{ "k2", "k1" }));
	list.find(a)->front = "k2";
	// a session belongs to one workspace: moved
	wslist::add_session(list, b, "k2");
	CHECK(list.find(a)->sessions == Strings{ "k1" } && list.find(a)->front.empty());
	CHECK(list.find(b)->sessions == Strings{ "k2" });
	wslist::remove_session(list, "k1");
	CHECK(list.find(a)->sessions.empty());
	wslist::add_session(list, "nope", "k3"); // no such workspace: nothing
	CHECK(list.find(b)->sessions == Strings{ "k2" });
}

void test_lines() {
	wslist::Entry e;
	CHECK(wslist::folders_line(e) == "No folder");
	e.roots = { "/src/api/" };
	CHECK(wslist::folders_line(e) == "api");
	e.roots = { "/src/api", "/src/web" };
	CHECK(wslist::folders_line(e) == "api + 1 folder");
	e.roots = { "/src/api", "/src/web", "/docs" };
	CHECK(wslist::folders_line(e) == "api + 2 folders");
	wslist::Activity a;
	CHECK(wslist::sessions_line(a).empty());
	a.sessions = 1;
	CHECK(wslist::sessions_line(a) == "1 session");
	a.sessions = 3;
	a.working = 2;
	CHECK(wslist::sessions_line(a) == "3 sessions \xC2\xB7 working");
	a.waiting = 1;
	CHECK(wslist::sessions_line(a) == "3 sessions \xC2\xB7 needs you");
	a.stuck = 1; // a stuck session says so first: it is why "working" never ends
	CHECK(wslist::sessions_line(a) == "3 sessions \xC2\xB7 stuck?");
}

void test_persistence() {
	wslist::List list;
	const std::string a = wslist::add(list, { "/src/api", "/src/web" }, 1765960000123);
	const std::string b = wslist::add(list, { "ssh://box/srv/app" }, 1765960000123);
	wslist::rename(list, b, "Prod box");
	list.find(a)->file = "/src/all.ced-workspace";
	wslist::add_session(list, a, "1765960000-1");
	wslist::add_session(list, a, "h-abc");
	list.find(a)->front = "h-abc";
	list.active = b;
	const auto back = wslist::parse(wslist::to_json(list).dump());
	CHECK(back && *back == list);
	// its bots folded / opened by the user (WORKSPACES, B5): kept; not chosen (-1): not written
	list.find(a)->bots = 0;
	list.find(b)->bots = 1;
	list.find(a)->engine = "codex"; // picked in New Workspace
	const auto folded = wslist::parse(wslist::to_json(list).dump());
	CHECK(folded && *folded == list);
	CHECK(back && back->find(a)->bots == -1);
	CHECK(back && back->find(a)->engine.empty());
	CHECK(folded && folded->find(a)->engine == "codex");

	CHECK(!wslist::parse("not json"));
	CHECK(!wslist::parse("{\"active\":\"x\"}"));
	CHECK(!wslist::parse("{\"workspaces\":{}}"));
	// an entry without an id is dropped; a duplicate id too; the active one gone: the first
	const auto partial = wslist::parse(R"({"active":"gone","workspaces":[{"name":"x"},{"id":"w1","roots":["/a/"]},{"id":"w1"},
		{"id":"w2","name":"","custom":true,"sessions":["k","k",3],"front":"other"}]})");
	CHECK(partial && partial->items.size() == 2 && partial->active == "w1");
	CHECK(partial && partial->items[0].roots == Strings{ "/a" } && partial->items[0].name == "Workspace 1");
	CHECK(partial && partial->items[1].name == "Workspace 2" && !partial->items[1].custom);
	CHECK(partial && partial->items[1].sessions == Strings{ "k" } && partial->items[1].front.empty());
	const auto none = wslist::parse(R"({"workspaces":[]})");
	CHECK(none && none->items.empty() && none->active.empty());
}

void test_workspace_file_name() {
	const auto f = WorkspaceFile::parse(R"({"name":"Payments","folders":[{"path":"api"},{"path":"/abs/web","name":"front"}]})", "/w");
	CHECK(f && f->name == "Payments" && f->folders.size() == 2 && f->names[1] == "front");
	const auto again = WorkspaceFile::parse(f->to_text("/w"), "/w");
	CHECK(again && again->name == "Payments" && again->folders == f->folders);
	// none: none written (files stay as they were)
	WorkspaceFile plain = *f;
	plain.name.clear();
	CHECK(plain.to_text("/w").find("\"name\":\"Payments\"") == std::string::npos);
	const auto old = WorkspaceFile::parse(R"({"folders":[{"path":"api"}]})", "/w");
	CHECK(old && old->name.empty());
}

void test_matches() {
	wslist::Entry e;
	e.name = "Payments API";
	e.roots = { "/src/pay-api", "/docs/Payments" };
	CHECK(wslist::matches(e, ""));
	CHECK(wslist::matches(e, "  "));
	CHECK(wslist::matches(e, "pay"));
	CHECK(wslist::matches(e, "API payments"));  // every word, any order (smart case: "API" exact about it)
	CHECK(!wslist::matches(e, "api PAYMENTS")); // an uppercase letter: case-sensitive
	CHECK(wslist::matches(e, "docs"));          // a folder
	CHECK(wslist::matches(e, "pmts"));          // fuzzy (core/fuzzy)
	CHECK(wslist::matches(e, "pay !web"));      // fzf's search syntax
	CHECK(!wslist::matches(e, "web"));
	CHECK(!wslist::matches(e, "pay web"));
}

// workspaces.lock: one window keeps workspaces.json; a lock left behind (a crash, a kill) never
// keeps the next launch out, whatever pid it holds
void test_lock() {
	namespace fs = std::filesystem;
	const fs::path dir = fs::temp_directory_path() / ("odin-lock-test-" + std::to_string(FileLock::this_pid()));
	std::error_code error;
	fs::remove_all(dir, error);
	const fs::path file = dir / "sub" / "workspaces.lock";
	{
		FileLock a;
		CHECK(!a.held());
		CHECK(a.acquire(file));                 // the folder is made
		CHECK(a.held() && fs::exists(file));
		CHECK(FileLock::holder_pid(file) == FileLock::this_pid());
		CHECK(a.acquire(file));                 // held already: still true
		FileLock b;
		CHECK(!b.acquire(file));                // another holder: refused
		CHECK(!b.held());
		a.release();
		CHECK(!a.held() && !fs::exists(file));  // released: the file goes
		CHECK(b.acquire(file));                 // the next one gets it
		b.release(false);
		CHECK(fs::exists(file));                // kept when asked
	}
	{
		// a stale lock file of a process long gone (or a live, unrelated one: a reused pid)
		std::ofstream(file) << "1\n";
		FileLock c;
		CHECK(c.acquire(file));
		CHECK(FileLock::holder_pid(file) == FileLock::this_pid()); // its pid rewritten
		FileLock d;
		CHECK(!d.acquire(file));
	} // c's destructor lets it go
	{
		FileLock e;
		CHECK(e.acquire(file));
	}
	CHECK(FileLock::holder_pid(dir / "none.lock") == 0);
	fs::remove_all(dir, error);
}

// Several workspaces on the SAME folder, each with its own sessions: a session pinned to one (started or
// opened there) shows only there, also after a restart (the list read back); a past session pinned to
// none (an engine's history) is owned by neither: each lists it apart, and it is pinned where it is opened
void test_same_folder() {
	wslist::List list;
	const std::string a = wslist::add(list, { "C:/dev/pro-ia" }, 1);
	const std::string b = wslist::add(list, { "c:\\dev\\pro-ia" }, 2); // the same folder written another way
	CHECK(a != b);
	const std::string cwd = "C:/dev/pro-ia/api";
	for (int restart = 0; restart < 2; ++restart) {
		for (const std::string& active : { a, b }) {
			list.active = active;
			// pinned: its own workspace's, never the other's, whichever is shown
			CHECK(wslist::listing(list, a, cwd, "") == (active == a ? wslist::Listing::Own : wslist::Listing::No));
			CHECK(wslist::listing(list, b, cwd, "") == (active == b ? wslist::Listing::Own : wslist::Listing::No));
			CHECK(wslist::assign(list, a, cwd, "").id == a && wslist::assign(list, b, cwd, "").id == b);
			// pinned to none: listed apart by the one shown, owned by neither
			CHECK(wslist::listing(list, "", cwd, "") == wslist::Listing::Folder);
			CHECK(!wslist::pinned(list, ""));
			// opened now: pinned to the one shown (not to the first one holding the folder)
			CHECK(wslist::assign(list, "", cwd, "").id == active);
		}
		// a restart: the list read back keeps both (the sessions' pins are their records')
		const std::optional<wslist::List> back = wslist::parse(wslist::to_json(list).dump());
		CHECK(back && back->items.size() == 2);
		if (back) list = *back;
	}
	// opened in B: pinned there, gone from A's list
	list.active = b;
	const std::string pin = wslist::assign(list, "", cwd, "").id;
	CHECK(pin == b);
	list.active = a;
	CHECK(wslist::listing(list, pin, cwd, "") == wslist::Listing::No);
	list.active = b;
	CHECK(wslist::listing(list, pin, cwd, "") == wslist::Listing::Own);
	// a workspace of another folder lists neither
	const std::string other = wslist::add(list, { "C:/dev/other" }, 3);
	list.active = other;
	CHECK(wslist::listing(list, "", cwd, "") == wslist::Listing::No);
	CHECK(wslist::listing(list, a, cwd, "") == wslist::Listing::No);
	// a pin to a workspace closed since: pinned to none again
	wslist::remove(list, a);
	CHECK(!wslist::pinned(list, a));
	list.active = b;
	CHECK(wslist::listing(list, a, cwd, "") == wslist::Listing::Folder);
	// a deeper workspace elsewhere does not take an unpinned session from the one shown that holds it
	wslist::List nested;
	const std::string top = wslist::add(nested, { "/src" }, 1);
	const std::string api = wslist::add(nested, { "/src/api" }, 1);
	nested.active = top;
	CHECK(wslist::assign(nested, "", "/src/api/x", "").id == top);
	nested.active = api;
	CHECK(wslist::assign(nested, "", "/src/api/x", "").id == api);
	CHECK(wslist::holds(*nested.find(top), "/src/api/x", "") && !wslist::holds(*nested.find(api), "/src/web", ""));
}

} // namespace


// several windows write workspaces.json: a workspace made in one is never lost by another's write
void test_list_merge() {
	wslist::List base;
	const std::string w1 = wslist::add(base, { "/dev" }, 1000);
	const std::string w2 = wslist::add(base, { "/dev" }, 1000);
	base.active = w1;
	// window A (shows w1): renames w1, makes w3
	wslist::List a = base;
	wslist::rename(a, w1, "Payments");
	const std::string w3 = wslist::add(a, { "/src" }, 2000);
	// window B (shows w2) wrote meanwhile: its tabs of w2, and w4 made there
	wslist::List disk = base;
	disk.find(w2)->sessions = { "s-b" };
	const std::string w4 = wslist::add(disk, { "/other" }, 3000);
	disk.active = w2;
	const wslist::List out = wslist::merge(base, a, disk);
	CHECK(out.items.size() == 4);
	CHECK(out.find(w1) && out.find(w1)->name == "Payments");
	CHECK(out.find(w2) && out.find(w2)->sessions == std::vector<std::string>{ "s-b" });
	CHECK(out.find(w3) != nullptr);
	CHECK(out.find(w4) != nullptr);
	CHECK(out.active == w1); // the writing window's
	// closed in one window (and not changed in the other): gone; closed here: gone too
	wslist::List b2 = disk;
	wslist::remove(b2, w4);
	CHECK(!wslist::merge(disk, b2, disk).find(w4));
	CHECK(!wslist::merge(disk, disk, b2).find(w4));
	// both windows made a "Workspace 3": the one made here takes the next free name
	{
		wslist::List here = base, there = base;
		const std::string mine3 = wslist::add(here, { "/x" }, 4000);
		const std::string theirs3 = wslist::add(there, { "/y" }, 5000);
		CHECK(here.find(mine3)->name == there.find(theirs3)->name);
		const wslist::List m = wslist::merge(base, here, there);
		CHECK(m.find(theirs3)->name == "Workspace 3");
		CHECK(m.find(mine3)->name == "Workspace 4");
	}
	// a window with nothing shown keeps the file's active one
	wslist::List none = disk;
	none.active.clear();
	CHECK(wslist::merge(disk, none, disk).active == w2);
}

// a closed workspace's sessions: archived, listed nowhere (not "From This Folder" of a sibling)
void test_archived() {
	wslist::List list;
	const std::string w1 = wslist::add(list, { "/dev" }, 1000);
	list.active = w1;
	const std::string gone = "w-gone-1";
	CHECK(wslist::archived(gone) == "closed:w-gone-1");
	CHECK(wslist::is_archived(wslist::archived(gone)));
	CHECK(!wslist::is_archived(w1));
	CHECK(wslist::listing(list, wslist::archived(gone), "/dev/api", "") == wslist::Listing::No);
	CHECK(wslist::listing(list, "", "/dev/api", "") == wslist::Listing::Folder); // never pinned: from its folder
	CHECK(!wslist::pinned(list, wslist::archived(gone)));                       // opened again: pinned where it opens
}

// a short lock another process holds for a write: waited for, then given up
void test_lock_wait() {
	namespace fs = std::filesystem;
	const fs::path file = fs::temp_directory_path() / ("odin-lockwait-" + std::to_string(FileLock::this_pid())) / "x.lock";
	FileLock a, b;
	CHECK(a.acquire(file));
	CHECK(!b.acquire_wait(file, 30)); // held: refused after the wait
	a.release();
	CHECK(b.acquire_wait(file, 30));
	b.release();
	std::error_code error;
	fs::remove_all(file.parent_path(), error);
}

// a folder missing on disk when the workspace opens stays in it, in its place; one the user removed goes
void test_keep_missing() {
	const Strings stored = { "/dev/a", "/mnt/usb/b", "/dev/c" };
	auto exists = [](const std::string& p) { return p != "/mnt/usb/b"; };
	// the window opened a and c (b was not there): b stays, between them
	CHECK(wslist::keep_missing(stored, { "/dev/a", "/dev/c" }, exists) == Strings({ "/dev/a", "/mnt/usb/b", "/dev/c" }));
	// the primary one missing: it stays first
	auto first_gone = [](const std::string& p) { return p != "/dev/a"; };
	CHECK(wslist::keep_missing(stored, { "/mnt/usb/b", "/dev/c" }, first_gone) == Strings({ "/dev/a", "/mnt/usb/b", "/dev/c" }));
	// c removed by the user (it is on disk): it goes; b (missing) stays
	CHECK(wslist::keep_missing(stored, { "/dev/a" }, exists) == Strings({ "/dev/a", "/mnt/usb/b" }));
	// a folder added: after the others; nothing doubled when the missing one is back in `now`
	CHECK(wslist::keep_missing(stored, { "/dev/a", "/mnt/usb/b", "/dev/c", "/dev/d" }, exists) == Strings({ "/dev/a", "/mnt/usb/b", "/dev/c", "/dev/d" }));
	// the same folder spelled with a trailing '/' (or another case on macOS / Windows) is not doubled
	CHECK(wslist::keep_missing({ "/dev/a/" }, { "/dev/a" }, [](const std::string&) { return false; }) == Strings({ "/dev/a" }));
	wslist::Entry e;
	e.roots = stored;
	CHECK(wslist::missing_roots(e, exists) == Strings({ "/mnt/usb/b" }));
	CHECK(wslist::missing_roots(e, {}).empty());
}

// core/path_key: one path equality for the ledger, scope, roots, badges, wslist (Windows cases are
// pure text: they hold on every platform)
void test_path_key() {
	using namespace ed::pathkey;
	// normal(): separators, the long-path prefix, a bare drive, the drive letter, repeated / trailing separators
	CHECK(normal("C:\\dev\\x\\") == "C:/dev/x");
	CHECK(normal("c:/dev/x") == "C:/dev/x");
	CHECK(normal("\\\\?\\C:\\dev\\x") == "C:/dev/x");
	CHECK(normal("\\\\?\\UNC\\srv\\share\\a") == "//srv/share/a");
	CHECK(normal("\\\\srv\\share\\") == "//srv/share");
	CHECK(normal("C:") == "C:/");
	CHECK(normal("c:\\") == "C:/");
	CHECK(normal("C:/dev//x") == "C:/dev/x");
	CHECK(normal("/a//b/") == "/a/b");
	CHECK(normal("/") == "/");
	CHECK(normal("ssh://host/x/") == "ssh://host/x");
	// same(): every spelling of one Windows folder
	CHECK(same("C:\\Dev\\Pro", "c:/dev/pro/"));
	CHECK(same("\\\\?\\C:\\dev", "c:/DEV"));
	CHECK(same("C:", "C:/"));
	CHECK(same("c:", "C:\\"));
	CHECK(same("\\\\?\\UNC\\Srv\\Share", "//srv/share/"));
	CHECK(!same("C:/dev", "D:/dev"));
	CHECK(!same("C:/dev/a", "C:/dev/ab"));
	CHECK(same("", "") && !same("", "/a"));
#if !defined(_WIN32) && !defined(__APPLE__)
	CHECK(!same("/dev/A", "/dev/a")); // a case-sensitive file system
#else
	CHECK(same("/dev/A", "/dev/a"));
#endif
	CHECK(same("/dev//a/", "/dev/a"));
	// under(): inside, the root itself, a drive root, never a sibling with a longer name
	CHECK(under("c:\\dev", "C:/Dev/x/y.txt"));
	CHECK(under("C:", "c:/anything"));
	CHECK(under("\\\\?\\C:\\dev\\", "c:/dev"));
	CHECK(!under("C:/dev/a", "C:/dev/ab"));
	CHECK(!under("C:/dev", "D:/dev/x"));
	CHECK(under("/", "/x"));
	// key(): what a map of paths is keyed by
	CHECK(key("C:\\Dev\\X\\") == key("c:/dev/x"));
	CHECK(key("\\\\?\\c:\\DEV") == "c:/dev");
	// a strict order that agrees with same(): a sorted list finds a path however it is spelled
	CHECK(compare_normal(normal("C:/Dev/a"), normal("c:/dev/A")) == 0);
	CHECK(compare_normal("C:/dev/a", "C:/dev/b") < 0 && compare_normal("C:/dev/b", "C:/dev/a") > 0);
	// stable file names: the same on every compiler and platform (FNV-1a 64)
	CHECK(fnv1a64("") == 0xcbf29ce484222325ull);
	CHECK(fnv1a64("a") == 0xaf63dc4c8601ec8cull);
	CHECK(stable_name("foobar") == "85944171f73967e8");
	CHECK(stable_name("odin-workspace:w1-1").size() == 16);
	// wslist and the rest go through it
	CHECK(wslist::same_path("\\\\?\\C:\\dev\\x", "c:/dev/x/"));
	CHECK(wslist::path_in("C:", "c:\\dev"));
	CHECK(wslist::normal("c:") == "C:/");
}

// a file named by std::hash before is taken over once by its stable name
void test_adopt_legacy() {
	namespace fs = std::filesystem;
	const fs::path dir = fs::temp_directory_path() / ("odin-adopt-" + std::to_string(::time(nullptr)));
	fs::create_directories(dir);
	const fs::path old = dir / "old.txt", now = dir / "new.txt";
	{ std::ofstream(old) << "tabs"; }
	CHECK(ed::files::adopt_legacy(now, old));
	CHECK(fs::exists(now) && !fs::exists(old));
	{ std::ofstream(old) << "stale"; }
	CHECK(!ed::files::adopt_legacy(now, old)); // the new one is there: the old one is not read again
	std::ifstream in(now);
	std::string text;
	std::getline(in, text);
	CHECK(text == "tabs");
	CHECK(!ed::files::adopt_legacy(dir / "x.txt", dir / "missing.txt"));
	CHECK(ed::files::same_path("C:\\dev\\x\\", "c:/DEV/x"));
	std::error_code error;
	fs::remove_all(dir, error);
}

int main() {
	test_path_key();
	test_adopt_legacy();
	test_keep_missing();
	test_list_merge();
	test_archived();
	test_lock_wait();
	test_same_folder();
	test_matches();
	test_lock();
	test_names();
	test_list_ops();
	test_paths();
	test_assignment();
	test_sessions();
	test_lines();
	test_persistence();
	test_workspace_file_name();
	std::printf("%d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
