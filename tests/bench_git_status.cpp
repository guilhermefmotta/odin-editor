// The status of 80 repositories (a ~/dev of microservices): the git command line as the editor
// ran it before (Git::refresh: rev-parse --show-toplevel, status, rev-parse --absolute-git-dir,
// one repository after the other) against git/status_engine (discovery + its cache, the gate,
// libgit2 on the workers). Not a test: run it by hand.
//   bench_git_status [dir]   (default $SCANX_DIR or <temp>/scanx/bench; "--regen" rebuilds the repositories)
#include "git/status_engine.hpp"
#include "git_fixture.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

namespace {

namespace fs = std::filesystem;
using namespace ed;
using Clock = std::chrono::steady_clock;

double ms_since(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }

constexpr int kRepos = 80;
constexpr int kFiles = 300;

void generate(const fs::path& ws) {
	std::printf("generating %d repositories in %s...\n", kRepos, ws.generic_string().c_str());
	fixture::fresh(ws);
	for (int i = 0; i < kRepos; ++i) {
		char name[32];
		std::snprintf(name, sizeof name, "svc-%02d", i);
		const fs::path d = ws / name;
		fixture::make_repo(d, kFiles, name);
		// dependencies and build output, ignored
		if (i % 5 == 0) {
			for (int f = 0; f < 400; ++f) fixture::write(d / "node_modules" / ("pkg" + std::to_string(f % 40)) / ("f" + std::to_string(f) + ".js"), "x");
		}
		if (i % 4 == 1) {
			for (int f = 0; f < 120; ++f) fixture::write(d / "target" / "classes" / ("C" + std::to_string(f) + ".class"), "x");
		}
		if (i % 6 == 2) {
			for (int f = 0; f < 60; ++f) fixture::write(d / "build" / ("o" + std::to_string(f) + ".o"), "x");
			fixture::write(d / "dist" / "app.js", "x");
		}
		// some changed: modified deep inside, untracked, staged
		if (i % 3 == 0) {
			fixture::write(d / "internal/service/file1.txt", "modified\n");
			fixture::write(d / "src/main/java/com/acme/file3.txt", "modified\n");
		}
		if (i % 4 == 2) {
			fixture::write(d / "NOTES.md", "untracked\n");
			for (int f = 0; f < 3; ++f) fixture::write(d / "scratch" / ("n" + std::to_string(f) + ".txt"), "x");
		}
		if (i % 7 == 3) {
			fixture::write(d / "docs/file2.txt", "staged\n");
			fixture::git(d, { "add", "docs/file2.txt" });
		}
	}
	// a marker: generated with these sizes
	files::write(ws / ".generated", std::to_string(kRepos) + " " + std::to_string(kFiles) + "\n");
}

struct Row {
	const char* what;
	double ms;
	uint64_t processes;
	std::string note;
};

} // namespace

int main(int argc, char** argv) {
	fs::path base;
	bool regen = false;
	for (int i = 1; i < argc; ++i) {
		if (std::strcmp(argv[i], "--regen") == 0) regen = true;
		else base = argv[i];
	}
	if (base.empty()) {
		const char* d = std::getenv("SCANX_DIR");
		base = d && *d ? fs::path(d) : fs::temp_directory_path() / "scanx" / "bench";
	}
	const fs::path ws = base / "ws";
	const fs::path config = base / "config";
	std::string marker;
	if (regen || !files::read(ws / ".generated", marker) || marker != std::to_string(kRepos) + " " + std::to_string(kFiles) + "\n") generate(ws);
	std::vector<Row> rows;

	// what one git process costs here
	{
		const int n = 30;
		const auto t = Clock::now();
		for (int i = 0; i < n; ++i) Process::run({ "git", "--version" }, ws);
		rows.push_back({ "spawn: git --version (mean of 30)", ms_since(t) / n, 1, "per process" });
	}
	const double spawn_ms = rows.back().ms;

	// discovery without a cache (the folder and two levels), then from the cache
	auto t = Clock::now();
	const auto found = gitstatus::discover(ws, 2);
	rows.push_back({ "discover: scan 2 levels", ms_since(t), 0, std::to_string(found.size()) + " repositories" });
	std::error_code error;
	fs::remove_all(config, error);
	gitstatus::save_index(config, ws, found);
	t = Clock::now();
	const auto cached = gitstatus::load_index(config, ws);
	rows.push_back({ "discover: from <config>/repo-index", ms_since(t), 0, std::to_string(cached ? cached->size() : 0) + " repositories" });

	// BEFORE: what Git::refresh ran, per repository, one after the other
	{
		const uint64_t p0 = gitstatus::processes_started();
		uint64_t processes = 0;
		double first = 0;
		size_t changed = 0;
		t = Clock::now();
		for (const auto& r : found) {
			Process::run({ "git", "rev-parse", "--show-toplevel" }, r.root);
			const ProcessResult st = Process::run({ "git", "--no-optional-locks", "status", "--porcelain=v2", "--branch", "-z" }, r.root);
			Process::run({ "git", "rev-parse", "--absolute-git-dir" }, r.root);
			processes += 3;
			if (first == 0) first = ms_since(t);
			changed += gitmodel::parse_status_v2(st.out).entries.empty() ? 0 : 1;
		}
		rows.push_back({ "BEFORE cli, serial: first repository", first, 3, "" });
		rows.push_back({ "BEFORE cli, serial: all 80", ms_since(t), processes + (gitstatus::processes_started() - p0),
			std::to_string(changed) + " with changes" });
	}
	// the command line on the engine's 8 workers (the fallback path)
	{
		gitstatus::Engine cli({ .workers = 8, .allow_libgit2 = false });
		cli.set_repos(found);
		const uint64_t p0 = gitstatus::processes_started();
		t = Clock::now();
		cli.sweep();
		cli.wait_idle();
		rows.push_back({ "cli on 8 workers: all 80", ms_since(t), gitstatus::processes_started() - p0, "" });
	}

	// AFTER: libgit2 on the workers, from the cached list
	{
		gitstatus::Engine engine({ .workers = 0 });
		std::atomic<double> first_ms{ 0 };
		std::atomic<int> published{ 0 };
		Clock::time_point start;
		engine.set_listener([&](const std::vector<gitstatus::SnapshotPtr>& c) {
			if (published.fetch_add(static_cast<int>(c.size())) == 0) first_ms = ms_since(start);
		});
		const uint64_t p0 = gitstatus::processes_started();
		start = Clock::now();
		const auto list = gitstatus::load_index(config, ws);
		engine.set_repos(*list);
		engine.sweep();
		engine.wait_idle();
		const double all = ms_since(start);
		size_t changed = 0;
		for (const auto& s : engine.snapshots()) changed += s->status.entries.empty() ? 0 : 1;
		rows.push_back({ "AFTER cold (cache + libgit2): first repository", first_ms.load(), 0, std::to_string(engine.worker_count()) + " workers" });
		rows.push_back({ "AFTER cold (cache + libgit2): all 80", all, gitstatus::processes_started() - p0,
			std::to_string(changed) + " with changes, " + std::to_string(engine.stats().libgit2) + " by libgit2" });

		// a refresh where nothing changed: the gate
		const auto before = engine.stats();
		t = Clock::now();
		engine.sweep();
		engine.wait_idle();
		const auto after = engine.stats();
		rows.push_back({ "AFTER refresh, nothing changed (gate)", ms_since(t), gitstatus::processes_started() - p0,
			std::to_string(after.computed - before.computed) + " computed, " + std::to_string(after.gate_hits - before.gate_hits) + " gated" });

		// one repository changed at its top level
		fixture::write(found[17].root / "CHANGELOG.md", "touched " + std::to_string(std::rand()) + "\n");
		const auto b2 = engine.stats();
		t = Clock::now();
		engine.sweep();
		engine.wait_idle();
		const auto a2 = engine.stats();
		rows.push_back({ "AFTER refresh, 1 repository changed", ms_since(t), gitstatus::processes_started() - p0,
			std::to_string(a2.computed - b2.computed) + " computed, " + std::to_string(a2.published - b2.published) + " published" });
		std::error_code e;
		fs::remove(found[17].root / "CHANGELOG.md", e);

		// the focused repository, forced (a watcher event): libgit2 vs one git status
		const int n = 20;
		t = Clock::now();
		for (int i = 0; i < n; ++i) engine.refresh_now(found[3], true);
		rows.push_back({ "focused repo, forced: libgit2 (mean of 20)", ms_since(t) / n, 0, "" });
		t = Clock::now();
		for (int i = 0; i < n; ++i) gitstatus::status_cli(found[3].root, false);
		rows.push_back({ "focused repo, forced: git status (mean of 20)", ms_since(t) / n, 1, "" });
	}

	std::printf("\n%-52s %10s %10s  %s\n", "measure", "ms", "processes", "note");
	for (const Row& r : rows) std::printf("%-52s %10.1f %10llu  %s\n", r.what, r.ms, static_cast<unsigned long long>(r.processes), r.note.c_str());
	std::printf("\nWindows estimate: every git process costs ~%.0f ms here; on Windows git.exe costs ~30-60 ms to start\n"
				"(the MSYS runtime, antivirus scanning). The serial CLI refresh of 80 repositories is 240 processes:\n"
				"~%.1f-%.1f s of start-up alone; the engine starts none.\n",
		spawn_ms, 240 * 0.030, 240 * 0.060);
	return 0;
}
