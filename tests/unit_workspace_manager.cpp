// The Workspaces table (src/workspace/workspace_manager_model, workspace_sizes): sizes as shown,
// folders counted once, a folder walked (its top-level items, symlinks not followed, a cancelled
// walk), linked worktrees found from a repository's git folder, the cache read back, the derived
// state, sorting and filtering, the "ago" times and the treemap's layout.
#include "workspace/workspace_manager_model.hpp"
#include "workspace/workspace_sizes.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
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
namespace fs = std::filesystem;

void write_file(const fs::path& p, size_t bytes) {
	fs::create_directories(p.parent_path());
	std::ofstream out(p, std::ios::binary);
	out << std::string(bytes, 'x');
}

void write_text(const fs::path& p, const std::string& text) {
	fs::create_directories(p.parent_path());
	std::ofstream out(p, std::ios::binary);
	out << text;
}

std::string generic(const fs::path& p) { return p.generic_string(); }

void test_human() {
	CHECK(wssize::human(0) == "0 B");
	CHECK(wssize::human(999) == "999 B");
	CHECK(wssize::human(1000) == "1.0 KB");
	CHECK(wssize::human(1500) == "1.5 KB");
	CHECK(wssize::human(34'000'000) == "34 MB");
	CHECK(wssize::human(1'500'000'000) == "1.5 GB");
	CHECK(wssize::human(999'960) == "1.0 MB"); // never "1000 KB"
	CHECK(wssize::human(2'000'000'000'000ULL) == "2.0 TB");
}

void test_outermost() {
	using V = std::vector<std::string>;
	CHECK(wssize::outermost({}) == V{});
	CHECK(wssize::outermost({ "/dev/api", "/dev" }) == V{ "/dev" });
	CHECK(wssize::outermost({ "/dev/api", "/dev/web", "/dev/api" }) == (V{ "/dev/api", "/dev/web" }));
	CHECK(wssize::outermost({ "/dev/api", "/dev/api-v2" }) == (V{ "/dev/api", "/dev/api-v2" })); // a prefix is not a parent
	CHECK(wssize::inside("/dev", "/dev/api/x"));
	CHECK(!wssize::inside("/dev/api", "/dev/api2"));
}

void test_scan(const fs::path& tmp) {
	const fs::path root = tmp / "proj";
	write_file(root / "a.txt", 100);
	write_file(root / "node_modules" / "x" / "big.bin", 5000);
	write_file(root / "node_modules" / "y.js", 300);
	write_file(root / "src" / "main.cpp", 1200);
	write_file(tmp / "outside" / "huge.bin", 100000);
	std::error_code ec;
	fs::create_directory_symlink(tmp / "outside", root / "link", ec); // not followed
	std::atomic<bool> cancel{ false };
	uint64_t last_progress = 0;
	const wssize::DirSize d = wssize::scan(root, cancel, [&](uint64_t b) { last_progress = b; });
	CHECK(d.complete);
	CHECK(d.bytes == 100 + 5000 + 300 + 1200);
	CHECK(d.files == 4);
	CHECK(last_progress == d.bytes);
	CHECK(d.top.size() >= 3);
	CHECK(d.top.size() >= 1 && d.top[0].name == "node_modules" && d.top[0].bytes == 5300 && d.top[0].dir);
	CHECK(d.top.size() >= 2 && d.top[1].name == "src" && d.top[1].bytes == 1200);
	CHECK(d.top.size() >= 3 && d.top[2].name == "a.txt" && !d.top[2].dir);
	CHECK(d.worktrees.empty());

	// cancelled before it starts: incomplete, a lower bound
	std::atomic<bool> stop{ true };
	const wssize::DirSize c = wssize::scan(root, stop);
	CHECK(!c.complete);
	CHECK(c.bytes < d.bytes);

	// a folder that is not there: nothing
	const wssize::DirSize none = wssize::scan(tmp / "nope", cancel);
	CHECK(none.bytes == 0 && none.files == 0 && none.complete);
}

void test_worktrees(const fs::path& tmp) {
	// a repository with two linked worktrees (as git lays them out), one of them pruned on disk
	const fs::path repo = tmp / "repo", wt1 = tmp / "repo-feature", wt2 = tmp / "gone";
	write_text(repo / ".git" / "HEAD", "ref: refs/heads/main\n");
	write_text(repo / ".git" / "worktrees" / "repo-feature" / "gitdir", generic(wt1 / ".git") + "\n");
	write_text(repo / ".git" / "worktrees" / "repo-feature" / "commondir", "../..\n");
	write_text(repo / ".git" / "worktrees" / "gone" / "gitdir", generic(wt2 / ".git") + "\n");
	write_text(wt1 / ".git", "gitdir: " + generic(repo / ".git" / "worktrees" / "repo-feature") + "\n");
	write_file(wt1 / "f.txt", 700);
	write_file(repo / "src" / "x.c", 10);

	const auto g = wssize::git_dir_of(repo / "src");
	CHECK(g && fs::equivalent(*g, repo / ".git"));
	const auto in_wt = wssize::git_dir_of(wt1);
	CHECK(in_wt && fs::equivalent(*in_wt, repo / ".git" / "worktrees" / "repo-feature"));
	CHECK(in_wt && fs::equivalent(wssize::common_dir(*in_wt), repo / ".git"));
	const std::vector<std::string> from_repo = wssize::linked_worktrees(repo / ".git");
	CHECK(from_repo.size() == 1);
	CHECK(from_repo.size() == 1 && fs::equivalent(fs::path(from_repo[0]), wt1));
	// from the worktree itself: the same list (its common git folder's)
	CHECK(in_wt && wssize::linked_worktrees(*in_wt) == from_repo);

	// a walk finds the worktrees of the repositories inside it
	write_text(tmp / "mono" / "svc" / ".git" / "HEAD", "ref: refs/heads/dev\n");
	write_text(tmp / "mono" / "svc" / ".git" / "worktrees" / "w" / "gitdir", generic(wt1 / ".git") + "\n");
	std::atomic<bool> cancel{ false };
	const wssize::DirSize mono = wssize::scan(tmp / "mono", cancel);
	CHECK(mono.worktrees.size() == 1);
	// and the root's own repository's
	const wssize::DirSize r = wssize::scan(repo, cancel);
	CHECK(r.worktrees.size() == 1);
	CHECK(r.bytes > 10); // its .git folder counts too
}

void test_cache() {
	wssize::Cache c;
	wssize::DirSize d;
	d.bytes = 123456789012ULL;
	d.files = 42;
	d.at = 1765960000000LL;
	d.top = { { "node_modules", 100, true }, { "a.txt", 5, false } };
	d.worktrees = { "/dev/api-wt" };
	c.dirs["/dev/api"] = d;
	wssize::DirSize part;
	part.complete = false;
	c.dirs["/dev/web"] = part;
	const auto back = wssize::parse(wssize::to_json(c).dump());
	CHECK(back.has_value());
	CHECK(back && *back == c);
	CHECK(!wssize::parse("nonsense"));
	CHECK(!wssize::parse("{\"version\":1}"));
	CHECK(wssize::fresh(d, d.at + 1000, 60000));
	CHECK(!wssize::fresh(d, d.at + 120000, 60000));
	CHECK(!wssize::fresh(part, 0, 60000));
}

wsman::Row row(std::string id, std::string name) {
	wsman::Row r;
	r.id = std::move(id);
	r.name = std::move(name);
	r.roots = { "/dev/" + r.name };
	return r;
}

void test_rows() {
	wsman::Row r = row("w1", "api");
	CHECK(wsman::stage_of(r) == wsman::Stage::Todo);
	r.sessions = 2;
	CHECK(wsman::stage_of(r) == wsman::Stage::Done);
	r.changes = 3;
	r.unreviewed = 1;
	CHECK(wsman::stage_of(r) == wsman::Stage::InReview);
	r.working = 1;
	CHECK(wsman::stage_of(r) == wsman::Stage::InProgress);
	r.missing = true;
	CHECK(wsman::stage_of(r) == wsman::Stage::Missing);
	CHECK(wsman::stage_label(wsman::Stage::InReview) == "In review");

	wsman::Row s = row("w2", "web");
	CHECK(wsman::sessions_line(s) == "\xE2\x80\x94");
	s.sessions = 3;
	CHECK(wsman::sessions_line(s) == "3");
	s.open = 1;
	CHECK(wsman::sessions_line(s) == "3 \xC2\xB7 1 open");
	CHECK(wsman::changes_line(s) == "\xE2\x80\x94");
	s.changes = 4;
	s.unreviewed = 2;
	CHECK(wsman::changes_line(s) == "4 \xC2\xB7 2 new");
	s.roots = { "/dev/web", "/dev/lib", "/dev/x" };
	CHECK(wsman::repository_line(s) == "web + 2 folders");
	s.folder_bytes = 10;
	s.worktree_bytes = 20;
	s.session_bytes = 5;
	CHECK(wsman::total(s) == 35);
}

void test_sort_filter() {
	std::vector<wsman::Row> rows;
	wsman::Row a = row("w1", "Payments"), b = row("w2", "api"), c = row("w3", "Web");
	a.used = 100, b.used = 300, c.used = 200;
	a.folder_bytes = 50, b.folder_bytes = 10, c.folder_bytes = 999;
	a.sessions = 1, b.sessions = 7, c.sessions = 7;
	b.branch = "feature/login";
	rows = { a, b, c };
	auto ids = [&] {
		std::string out;
		for (const wsman::Row& r : rows) out += r.id + " ";
		return out;
	};
	wsman::sort_rows(rows, wsman::Sort::Active);
	CHECK(ids() == "w2 w3 w1 ");
	wsman::sort_rows(rows, wsman::Sort::Size);
	CHECK(ids() == "w3 w1 w2 ");
	wsman::sort_rows(rows, wsman::Sort::Name); // case ignored
	CHECK(ids() == "w2 w1 w3 ");
	wsman::sort_rows(rows, wsman::Sort::Sessions); // a tie by name
	CHECK(ids() == "w2 w3 w1 ");
	CHECK(wsman::sort_of("size") == wsman::Sort::Size);
	CHECK(wsman::sort_of("repo") == wsman::Sort::Repository);
	CHECK(!wsman::sort_of("bogus"));
	CHECK(wsman::sort_key(wsman::Sort::Changes) == "changes");
	CHECK(wsman::sorts().size() == 7 && wsman::sorts().front() == wsman::Sort::Active);

	CHECK(wsman::matches(a, ""));
	CHECK(wsman::matches(a, "pay"));
	CHECK(wsman::matches(b, "login")); // its branch
	CHECK(wsman::matches(c, "dev/web")); // its folder
	CHECK(!wsman::matches(a, "zzz"));
}

void test_ago() {
	const int64_t now = 1'800'000'000'000LL;
	CHECK(wsman::ago(0, now) == "Never");
	CHECK(wsman::ago(now - 5'000, now) == "Just now");
	CHECK(wsman::ago(now - 5 * 60'000, now) == "5 min ago");
	CHECK(wsman::ago(now - 3 * 3'600'000LL, now) == "3 h ago");
	CHECK(wsman::ago(now - 30 * 3'600'000LL, now) == "Yesterday");
	CHECK(wsman::ago(now - 4 * 86'400'000LL, now) == "4 days ago");
	CHECK(wsman::ago(now - 21 * 86'400'000LL, now) == "3 weeks ago");
	CHECK(wsman::ago(now + 60'000, now) == "Just now"); // a clock a little ahead
}

void test_squarify() {
	CHECK(wsman::squarify({}, 0, 0, 100, 100).empty());
	CHECK(wsman::squarify({ 1.0 }, 0, 0, 0, 100).empty());
	const std::vector<wsman::Rect> one = wsman::squarify({ 5.0 }, 10, 20, 300, 100);
	CHECK(one.size() == 1 && one[0].x == 10 && one[0].y == 20 && one[0].w == 300 && one[0].h == 100);

	const std::vector<double> w = { 6, 6, 4, 3, 2, 2, 1, 0, -3 };
	const float W = 600, H = 400;
	const std::vector<wsman::Rect> rects = wsman::squarify(w, 0, 0, W, H);
	CHECK(rects.size() == 7); // the zero and the negative left out
	double sum = 0;
	for (double x : w)
		if (x > 0) sum += x;
	double area = 0;
	for (const wsman::Rect& r : rects) {
		area += static_cast<double>(r.w) * r.h;
		// inside the bounds
		CHECK(r.x >= -0.01f && r.y >= -0.01f && r.x + r.w <= W + 0.01f && r.y + r.h <= H + 0.01f);
		// its area proportional to its weight
		const double want = w[r.index] / sum * W * H;
		CHECK(std::fabs(static_cast<double>(r.w) * r.h - want) < want * 0.01 + 1.0);
	}
	CHECK(std::fabs(area - W * H) < 2.0);
	// no two overlap
	for (size_t i = 0; i < rects.size(); ++i)
		for (size_t j = i + 1; j < rects.size(); ++j) {
			const wsman::Rect &a = rects[i], &b = rects[j];
			const float ox = std::min(a.x + a.w, b.x + b.w) - std::max(a.x, b.x);
			const float oy = std::min(a.y + a.h, b.y + b.h) - std::max(a.y, b.y);
			CHECK(ox <= 0.01f || oy <= 0.01f);
		}
	// the biggest first, and squarish (the classic example's worst ratio stays under 3)
	CHECK(rects[0].index == 0 || rects[0].index == 1);
	for (const wsman::Rect& r : rects) CHECK(std::max(r.w / r.h, r.h / r.w) < 3.0f);
}

} // namespace

int main() {
	const fs::path tmp = fs::temp_directory_path() / ("odin-wsman-test-" + std::to_string(std::rand()));
	std::error_code ec;
	fs::remove_all(tmp, ec);
	fs::create_directories(tmp);
	test_human();
	test_outermost();
	test_scan(tmp);
	test_worktrees(tmp);
	test_cache();
	test_rows();
	test_sort_filter();
	test_ago();
	test_squarify();
	fs::remove_all(tmp, ec);
	std::printf("%d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
