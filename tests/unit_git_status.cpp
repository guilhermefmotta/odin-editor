// git/status_engine: discovery and its cache, the mtime gate, libgit2's status against
// `git status --porcelain=v2` on real repositories (modified, staged, untracked, deleted, renamed,
// conflicted, submodule, worktree, no commit yet, upstream), the engine's workers under load.
// Scratch repositories in $SCANX_DIR (default: <temp>/scanx/unit).
#include "git/status_engine.hpp"
#include "git_fixture.hpp"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <thread>

namespace {

namespace fs = std::filesystem;
using namespace ed;
using fixture::git;
using fixture::write;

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

fs::path scratch() {
	if (const char* d = std::getenv("SCANX_DIR"); d && *d) return fs::path(d);
	return fs::temp_directory_path() / "scanx" / "unit";
}

std::string describe(const gitmodel::RepoStatus& s) {
	std::string out = "branch=" + s.branch + " up=" + s.upstream + " +" + std::to_string(s.ahead) + " -" + std::to_string(s.behind) + "\n";
	for (const auto& e : s.entries) {
		out += "    ";
		out += e.index;
		out += e.worktree;
		out += " " + e.path;
		if (!e.orig_path.empty()) out += " <- " + e.orig_path;
		out += e.kind == gitmodel::EntryKind::Unmerged ? " (unmerged)" : e.kind == gitmodel::EntryKind::Renamed ? " (renamed)" : "";
		out += "\n";
	}
	return out;
}

// libgit2 says what git says
bool parity(const std::string& name, const fs::path& root, bool recurse = false) {
	std::string why;
	const auto lg = gitstatus::status_libgit2(root, recurse, &why);
	const gitstatus::StatusResult cli = gitstatus::status_cli(root, recurse);
	if (!lg) {
		std::printf("  %s: libgit2 failed: %s\n", name.c_str(), why.c_str());
		return false;
	}
	if (!cli.ok) {
		std::printf("  %s: git failed: %s\n", name.c_str(), cli.error.c_str());
		return false;
	}
	const bool same = gitstatus::same_status(lg->status, cli.status) && lg->head == cli.head;
	if (!same) {
		std::printf("  %s differs\n  libgit2 (head %s): %s  git (head %s): %s", name.c_str(), lg->head.c_str(), describe(lg->status).c_str(),
			cli.head.c_str(), describe(cli.status).c_str());
	}
	return same;
}

// ---------------------------------------------------------------------------

void test_discovery(const fs::path& base) {
	const fs::path root = base / "disc";
	fixture::fresh(root);
	fixture::make_repo(root / "alpha", 3);
	fixture::make_repo(root / "group" / "beta", 3);          // two levels down
	fixture::make_repo(root / "deep" / "er" / "gamma", 3);   // three: not looked for
	fixture::make_repo(root / "node_modules" / "dep", 2);    // dependencies: skipped
	fixture::make_repo(root / ".cache" / "hidden", 2);       // hidden: skipped
	fs::create_directories(root / "plain" / "folder");
	write(root / "bogus" / ".git" / "nothing", "");           // a .git without HEAD: not a repository
	// a worktree of alpha: a .git file
	git(root / "alpha", { "worktree", "add", "-q", "-b", "wt", files::generic(root / "alpha-wt") });

	const auto found = gitstatus::discover(root, 2);
	std::vector<std::string> names;
	for (const auto& r : found) names.push_back(files::relative_to(r.root, root));
	CHECK(names == (std::vector<std::string>{ "alpha", "alpha-wt", "group/beta" }));
	bool worktree_seen = false;
	for (const auto& r : found) {
		if (r.root.filename() == "alpha-wt") {
			// git writes the real path (/tmp -> /private/tmp on macOS)
			auto real = [](const fs::path& p) { return fs::weakly_canonical(p); };
			worktree_seen = r.worktree && files::same_path(real(r.common_dir), real(root / "alpha" / ".git"));
			CHECK(files::same_path(real(r.git_dir), real(root / "alpha" / ".git" / "worktrees" / "alpha-wt")));
		}
	}
	CHECK(worktree_seen);
	// one level: only the direct children
	CHECK(gitstatus::discover(root, 1).size() == 2);
	// the root itself a repository
	CHECK(gitstatus::discover(root / "alpha", 2).size() == 1);

	// locate: from a folder deep inside, the top of its repository (no process)
	const auto at = gitfiles::locate(root / "alpha" / "src" / "main");
	CHECK(at && files::same_path(at->root, root / "alpha"));
	CHECK(!gitfiles::locate(root / "plain" / "folder") || !files::same_path(gitfiles::locate(root / "plain" / "folder")->root, root / "plain"));
	CHECK(gitfiles::head_resolves(*gitfiles::repo_at(root / "alpha")).value_or(false));
	CHECK(gitfiles::branch(*gitfiles::repo_at(root / "alpha-wt")) == "wt");

	// the cache: written, read back, tied to its root
	const fs::path config = base / "config";
	fixture::fresh(config);
	CHECK(!gitstatus::load_index(config, root));
	CHECK(gitstatus::save_index(config, root, found));
	CHECK(gitstatus::index_file(config, root).parent_path().filename() == "repo-index");
	const auto loaded = gitstatus::load_index(config, root);
	CHECK(loaded && loaded->size() == found.size());
	if (loaded && loaded->size() == found.size()) {
		for (size_t i = 0; i < found.size(); ++i) {
			CHECK(files::same_path((*loaded)[i].root, found[i].root));
			CHECK(files::same_path((*loaded)[i].git_dir, found[i].git_dir));
			CHECK((*loaded)[i].worktree == found[i].worktree);
		}
	}
	CHECK(gitstatus::index_file(config, root) != gitstatus::index_file(config, root / "group"));
	CHECK(!gitstatus::load_index(config, root / "group"));
	// a broken file is no index
	files::write(gitstatus::index_file(config, root), "{ not json");
	CHECK(!gitstatus::load_index(config, root));
}

void test_gate(const fs::path& base) {
	const fs::path dir = base / "gate";
	fixture::make_repo(dir, 9);
	const auto repo = *gitfiles::repo_at(dir);
	const uint64_t s0 = gitstatus::stamp(repo);
	CHECK(s0 != 0);
	CHECK(gitstatus::stamp(repo) == s0); // nothing moved

	// dependencies and build output move nothing (their folders being made, once, do)
	write(dir / "node_modules" / "left-pad" / "index.js", "module.exports = 1;\n");
	write(dir / "target" / "classes" / "A.class", "x");
	const uint64_t s1 = gitstatus::stamp(repo);
	CHECK(s1 == s0);
	write(dir / "node_modules" / "right-pad" / "index.js", "module.exports = 2;\n");
	write(dir / "target" / "classes" / "B.class", "x");
	CHECK(gitstatus::stamp(repo) == s1);

	// a top-level file edited
	std::this_thread::sleep_for(std::chrono::milliseconds(5));
	write(dir / "README.md", "# changed\n");
	const uint64_t s2 = gitstatus::stamp(repo);
	CHECK(s2 != s1);
	// a new top-level folder
	write(dir / "newdir" / "a.txt", "a");
	const uint64_t s3 = gitstatus::stamp(repo);
	CHECK(s3 != s2);
	// a file added to the index
	git(dir, { "add", "README.md" });
	const uint64_t s4 = gitstatus::stamp(repo);
	CHECK(s4 != s3);
	// a commit (index, the branch's ref)
	git(dir, { "commit", "-q", "-m", "readme" });
	const uint64_t s5 = gitstatus::stamp(repo);
	CHECK(s5 != s4);
	// another branch checked out (HEAD)
	git(dir, { "switch", "-q", "-c", "feature" });
	const uint64_t s6 = gitstatus::stamp(repo);
	CHECK(s6 != s5);
	CHECK(gitstatus::stamp(repo) == s6);
	// a merge in progress: MERGE_HEAD in the git folder
	write(dir / ".git" / "MERGE_HEAD", "0000000000000000000000000000000000000000\n");
	CHECK(gitstatus::stamp(repo) != s6);
	fs::remove(dir / ".git" / "MERGE_HEAD");
	// gone
	gitfiles::RepoInfo gone = repo;
	gone.git_dir = base / "nowhere" / ".git";
	CHECK(gitstatus::stamp(gone) == 0);
}

void test_parity(const fs::path& base) {
	const fs::path p = base / "parity";
	fixture::fresh(p);

	// modified, staged, both, deleted, staged deletion, added, added then modified, untracked
	{
		const fs::path d = p / "mixed";
		fixture::make_repo(d, 12);
		write(d / "docs" / "file2.txt", "changed\n");                         // .M
		write(d / "internal/service/file1.txt", "staged\n");                  // M.
		git(d, { "add", "internal/service/file1.txt" });
		write(d / "internal/service/file4.txt", "staged\n");                  // MM
		git(d, { "add", "internal/service/file4.txt" });
		write(d / "internal/service/file4.txt", "and changed again\n");
		fs::remove(d / "docs" / "file5.txt");                                  // .D
		git(d, { "rm", "-q", "docs/file8.txt" });                              // D.
		write(d / "added.txt", "new\n");                                       // A.
		git(d, { "add", "added.txt" });
		write(d / "added2.txt", "new\n");                                      // AM
		git(d, { "add", "added2.txt" });
		write(d / "added2.txt", "newer\n");
		write(d / "untracked.txt", "u\n");                                     // ?
		write(d / "newfolder" / "a.txt", "a\n");                               // ? newfolder/
		write(d / "newfolder" / "sub" / "b.txt", "b\n");
		write(d / "debug.log", "ignored\n");                                   // ignored: not listed
		write(d / "node_modules" / "x" / "y.js", "ignored\n");
		write(d / "onlyignored" / "z.log", "ignored\n");                       // a folder of ignored files: not listed
		CHECK(parity("mixed", d));
		CHECK(parity("mixed -uall", d, true));
		// libgit2's own reading of the same repository
		const auto lg = gitstatus::status_libgit2(d, false);
		CHECK(lg && lg->status.entries.size() == 9);
	}
	// renamed (staged), renamed and modified
	{
		const fs::path d = p / "renamed";
		fixture::make_repo(d, 6);
		git(d, { "mv", "docs/file2.txt", "docs/renamed2.txt" });
		git(d, { "mv", "internal/service/file1.txt", "moved.txt" });
		write(d / "moved.txt", "internal line 1\nsecond line\nthird\n");
		CHECK(parity("renamed", d));
		const auto lg = gitstatus::status_libgit2(d, false);
		int renames = 0;
		if (lg) {
			for (const auto& e : lg->status.entries) renames += e.kind == gitmodel::EntryKind::Renamed ? 1 : 0;
		}
		CHECK(renames == 2);
	}
	// conflicts: both modified, deleted by them, both added
	{
		const fs::path d = p / "conflict";
		fixture::make_repo(d, 6);
		git(d, { "switch", "-q", "-c", "other" });
		write(d / "README.md", "theirs\n");
		fs::remove(d / "docs" / "file2.txt");
		write(d / "both.txt", "theirs\n");
		git(d, { "add", "-A" });
		git(d, { "commit", "-q", "-m", "theirs" });
		git(d, { "switch", "-q", "main" });
		write(d / "README.md", "ours\n");
		write(d / "docs" / "file2.txt", "ours changed\n");
		write(d / "both.txt", "ours\n");
		git(d, { "add", "-A" });
		git(d, { "commit", "-q", "-m", "ours" });
		git(d, { "merge", "other" }, true); // fails: conflicts
		CHECK(parity("conflict", d));
		const auto lg = gitstatus::status_libgit2(d, false);
		CHECK(lg && lg->status.count_conflicts() == 3);
	}
	// a submodule, its commit moved and its content changed
	{
		const fs::path sub = p / "sub-origin";
		fixture::make_repo(sub, 3, "sub");
		const fs::path d = p / "super";
		fixture::make_repo(d, 3);
		git(d, { "submodule", "add", "-q", files::generic(sub), "libs/sub" });
		git(d, { "commit", "-q", "-m", "submodule" });
		CHECK(parity("submodule clean", d));
		write(d / "libs" / "sub" / "README.md", "dirty\n");
		CHECK(parity("submodule dirty", d));
		git(d / "libs" / "sub", { "commit", "-q", "-am", "moved" });
		CHECK(parity("submodule moved", d));
	}
	// a worktree: its own index and HEAD
	{
		const fs::path d = p / "main-repo";
		fixture::make_repo(d, 4);
		const fs::path wt = p / "main-repo-wt";
		git(d, { "worktree", "add", "-q", "-b", "topic", files::generic(wt) });
		write(wt / "README.md", "worktree edit\n");
		write(wt / "fresh.txt", "new\n");
		CHECK(parity("worktree", wt));
		CHECK(parity("worktree's main", d));
		const auto lg = gitstatus::status_libgit2(wt, false);
		CHECK(lg && lg->status.branch == "topic");
	}
	// no commit yet: staged files on an unborn branch
	{
		const fs::path d = p / "unborn";
		fixture::fresh(d);
		git(d, { "init", "-q" });
		write(d / "a.txt", "a\n");
		write(d / "b.txt", "b\n");
		git(d, { "add", "a.txt" });
		CHECK(parity("unborn", d));
		const auto lg = gitstatus::status_libgit2(d, false);
		CHECK(lg && lg->status.branch == "main" && lg->head.empty());
	}
	// an upstream: ahead and behind; then a detached HEAD
	{
		const fs::path origin = p / "origin.git";
		fixture::make_repo(p / "seed", 3);
		fixture::fresh(origin);
		git(p, { "clone", "-q", "--bare", files::generic(p / "seed"), files::generic(origin) });
		git(p, { "clone", "-q", files::generic(origin), files::generic(p / "clone-a") });
		git(p, { "clone", "-q", files::generic(origin), files::generic(p / "clone-b") });
		write(p / "clone-b" / "README.md", "pushed\n");
		git(p / "clone-b", { "commit", "-q", "-am", "b" });
		git(p / "clone-b", { "push", "-q" });
		git(p / "clone-a", { "fetch", "-q" });
		write(p / "clone-a" / "docs" / "file2.txt", "local\n");
		git(p / "clone-a", { "commit", "-q", "-am", "a1" });
		write(p / "clone-a" / "docs" / "file2.txt", "local 2\n");
		git(p / "clone-a", { "commit", "-q", "-am", "a2" });
		CHECK(parity("upstream", p / "clone-a"));
		const auto lg = gitstatus::status_libgit2(p / "clone-a", false);
		CHECK(lg && lg->status.upstream == "origin/main" && lg->status.ahead == 2 && lg->status.behind == 1);
		git(p / "clone-a", { "checkout", "-q", "--detach", "HEAD~1" });
		CHECK(parity("detached", p / "clone-a"));
	}
	// what libgit2 must not read: a sparse checkout goes to git
	{
		const fs::path d = p / "sparse";
		fixture::make_repo(d, 6);
		git(d, { "config", "core.sparseCheckout", "true" });
		std::string why;
		CHECK(!gitstatus::status_libgit2(d, false, &why));
		CHECK(why == "sparse checkout");
		const uint64_t before = gitstatus::processes_started();
		const auto r = gitstatus::status_of(d, false);
		CHECK(r.ok && r.backend == gitstatus::Backend::Cli);
		CHECK(gitstatus::processes_started() == before + 1);
	}
}

void test_engine(const fs::path& base) {
	const fs::path root = base / "engine";
	fixture::fresh(root);
	std::vector<gitfiles::RepoInfo> repos;
	for (int i = 0; i < 6; ++i) {
		fixture::make_repo(root / ("svc" + std::to_string(i)), 8, "svc" + std::to_string(i));
		repos.push_back(*gitfiles::repo_at(root / ("svc" + std::to_string(i))));
	}
	write(root / "svc2" / "docs" / "file2.txt", "dirty\n");

	gitstatus::Engine engine({ .workers = 3 });
	std::atomic<int> published{ 0 };
	engine.set_listener([&](const std::vector<gitstatus::SnapshotPtr>& changed) { published += static_cast<int>(changed.size()); });
	engine.set_repos(repos);
	CHECK(engine.repos().size() == 6);

	// the first sweep computes them all, in process
	std::atomic<int> done{ 0 };
	std::atomic<bool> any{ false };
	const uint64_t spawned = gitstatus::processes_started();
	engine.sweep(std::chrono::milliseconds(0), [&](bool changed) {
		any = changed;
		++done;
	});
	engine.wait_idle();
	for (int i = 0; i < 200 && done == 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
	CHECK(done == 1 && any);
	auto s = engine.stats();
	CHECK(s.computed == 6 && s.libgit2 == 6 && s.cli == 0);
	CHECK(gitstatus::processes_started() == spawned); // no git process
	CHECK(published == 6);
	const auto dirty = engine.get(root / "svc2");
	CHECK(dirty && dirty->ok && dirty->status.entries.size() == 1 && dirty->backend == gitstatus::Backend::Libgit2);
	CHECK(engine.get(root / "svc1") && engine.get(root / "svc1")->status.entries.empty());

	// nothing moved: the gate keeps every status, nothing published
	done = 0;
	engine.sweep(std::chrono::milliseconds(0), [&](bool changed) {
		any = changed;
		++done;
	});
	engine.wait_idle();
	for (int i = 0; i < 200 && done == 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
	CHECK(done == 1 && !any);
	CHECK(engine.stats().computed == 6);
	CHECK(engine.stats().gate_hits == 6);
	CHECK(published == 6);

	// one repository changed: only it is computed and published
	write(root / "svc4" / "NEW.md", "new\n");
	engine.sweep();
	engine.wait_idle();
	CHECK(engine.stats().computed == 7);
	CHECK(published == 7);
	CHECK(engine.get(root / "svc4")->status.entries.size() == 1);
	CHECK(engine.get(root / "svc4")->version == 2);

	// deep inside a folder, the gate sees nothing; a forced request does
	write(root / "svc1" / "src" / "main" / "java" / "com" / "acme" / "file0.txt", "deep edit\n");
	engine.sweep();
	engine.wait_idle();
	CHECK(engine.get(root / "svc1")->status.entries.empty());
	engine.request(root / "svc1", gitstatus::Engine::Priority::High, true);
	engine.wait_idle();
	CHECK(engine.get(root / "svc1")->status.entries.size() == 1);
	// ... and so does a sweep for statuses older than a moment
	write(root / "svc3" / "internal" / "service" / "file1.txt", "deep edit\n");
	std::this_thread::sleep_for(std::chrono::milliseconds(20));
	engine.sweep(std::chrono::milliseconds(10));
	engine.wait_idle();
	CHECK(engine.get(root / "svc3")->status.entries.size() == 1);

	// expanded: the untracked folder file by file
	write(root / "svc0" / "newdir" / "a.txt", "a");
	write(root / "svc0" / "newdir" / "b.txt", "b");
	engine.request(root / "svc0", gitstatus::Engine::Priority::High, true);
	engine.wait_idle();
	CHECK(engine.get(root / "svc0")->status.entries.size() == 1);
	engine.set_expanded(root / "svc0", true);
	engine.sweep();
	engine.wait_idle();
	CHECK(engine.get(root / "svc0")->status.entries.size() == 2);

	// refresh_now on the caller's thread; an unknown repository joins
	fixture::make_repo(root / "late", 3);
	const auto late = engine.refresh_now(*gitfiles::repo_at(root / "late"), false);
	CHECK(late && late->ok && late->status.branch == "main");
	CHECK(engine.repos().size() == 7);
	// forgotten when the list no longer has it
	engine.set_repos(repos);
	CHECK(!engine.get(root / "late"));

	// the command line only (the fallback): the same statuses
	gitstatus::Engine cli({ .workers = 2, .allow_libgit2 = false });
	cli.set_repos(repos);
	cli.sweep();
	cli.wait_idle();
	CHECK(cli.stats().cli == 6 && cli.stats().libgit2 == 0);
	for (const auto& r : repos) {
		const auto a = engine.get(r.root), b = cli.get(r.root);
		const bool same = a && b && gitstatus::same_status(a->status, b->status) && a->head == b->head;
		if (!same && r.root.filename() != "svc0") CHECK(same); // svc0 is expanded in the first engine only
	}
}

// many threads at once: sweeps, requests, refresh_now, reads, edits; nothing breaks, the end
// state is git's
void test_concurrency(const fs::path& base) {
	const fs::path root = base / "concurrent";
	fixture::fresh(root);
	std::vector<gitfiles::RepoInfo> repos;
	for (int i = 0; i < 8; ++i) {
		fixture::make_repo(root / ("r" + std::to_string(i)), 20);
		repos.push_back(*gitfiles::repo_at(root / ("r" + std::to_string(i))));
	}
	gitstatus::Engine engine({ .workers = 8 });
	std::atomic<int> told{ 0 };
	engine.set_listener([&](const std::vector<gitstatus::SnapshotPtr>& c) { told += static_cast<int>(c.size()); });
	engine.set_repos(repos);
	std::atomic<bool> stop{ false };
	std::vector<std::thread> threads;
	for (int t = 0; t < 4; ++t) {
		threads.emplace_back([&, t] {
			for (int n = 0; n < 40 && !stop; ++n) {
				const auto& r = repos[static_cast<size_t>((t + n) % repos.size())];
				switch (n % 4) {
				case 0: engine.sweep(); break;
				case 1: engine.request(r.root, n % 8 == 1 ? gitstatus::Engine::Priority::High : gitstatus::Engine::Priority::Low, n % 3 == 0); break;
				case 2: engine.refresh_now(r, true); break;
				default:
					for (const auto& s : engine.snapshots()) (void)s->status.entries.size();
					break;
				}
			}
		});
	}
	threads.emplace_back([&] {
		for (int n = 0; n < 30; ++n) {
			write(root / ("r" + std::to_string(n % 8)) / ("top" + std::to_string(n) + ".txt"), "x");
			std::this_thread::sleep_for(std::chrono::milliseconds(2));
		}
	});
	for (auto& t : threads) t.join();
	engine.sweep(std::chrono::milliseconds(0));
	engine.wait_idle();
	for (const auto& r : repos) engine.refresh_now(r, true);
	bool all_same = true;
	for (const auto& r : repos) {
		const auto snap = engine.get(r.root);
		const auto cli = gitstatus::status_cli(r.root, false);
		if (!snap || !cli.ok || !gitstatus::same_status(snap->status, cli.status)) all_same = false;
	}
	CHECK(all_same);
	CHECK(told > 0);
	CHECK(engine.idle());
}

} // namespace

int main() {
	const fs::path base = scratch();
	fixture::fresh(base);
	if (!ed::Process::run({ "git", "--version" }, base).started) {
		std::printf("git is not installed: skipped\n");
		return 0;
	}
	test_discovery(base);
	test_gate(base);
	test_parity(base);
	test_engine(base);
	test_concurrency(base);
	std::printf("%d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
