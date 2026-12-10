// "Clone a repository…" without a window (src/git/clone): URLs typed or pasted, the folder name,
// git clone --progress read into a fraction, the errors told in words, the repository lists of glab /
// gh (a fake script answers as both: tests/fakes/fake_forge_repos.py), and real clones of a local bare
// repository into a temporary folder (git directly, and through the fake gh's `repo clone`). No network.
#include "git/clone.hpp"

#include "core/files.hpp"
#include "git_fixture.hpp"

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <mutex>
#include <string>

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(condition)                                                                       \
	do {                                                                                       \
		++g_checks;                                                                            \
		if (!(condition)) {                                                                    \
			++g_failures;                                                                      \
			std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #condition); \
		}                                                                                      \
	} while (0)

using namespace ed;
using clone::Url;

void test_urls() {
	Url u = clone::parse_url("https://github.com/acme/web-app.git");
	CHECK(u.kind == Url::Kind::Https && u.host == "github.com" && u.path == "acme/web-app" && u.name == "web-app" && u.forge == ci::Forge::GitHub);
	CHECK(u.url == "https://github.com/acme/web-app.git");
	u = clone::parse_url("  git@gitlab.com:group/sub/api.git \n");
	CHECK(u.kind == Url::Kind::Ssh && u.host == "gitlab.com" && u.path == "group/sub/api" && u.name == "api" && u.forge == ci::Forge::GitLab);
	CHECK(u.url == "git@gitlab.com:group/sub/api.git");
	u = clone::parse_url("ssh://git@git.acme.io:2222/platform/core");
	CHECK(u.kind == Url::Kind::Ssh && u.host == "git.acme.io" && u.path == "platform/core" && u.name == "core");
	CHECK(u.url == "ssh://git@git.acme.io:2222/platform/core");
	// a self-hosted GitLab named in glab's configuration
	u = clone::parse_url("https://code.acme.io/team/app", { "code.acme.io" }, {});
	CHECK(u.forge == ci::Forge::GitLab);
	// web pages: GitHub's tree / pull, GitLab's /-/
	u = clone::parse_url("https://github.com/acme/web-app/tree/feature/login");
	CHECK(u.path == "acme/web-app" && u.branch == "feature/login" && u.url == "https://github.com/acme/web-app.git");
	u = clone::parse_url("https://github.com/acme/web-app/pull/42");
	CHECK(u.path == "acme/web-app" && u.branch.empty());
	u = clone::parse_url("https://gitlab.com/group/sub/api/-/tree/dev");
	CHECK(u.path == "group/sub/api" && u.branch == "dev" && u.url == "https://gitlab.com/group/sub/api.git");
	u = clone::parse_url("https://gitlab.com/group/api/-/merge_requests/3");
	CHECK(u.path == "group/api" && u.url == "https://gitlab.com/group/api.git");
	// no scheme: https
	u = clone::parse_url("github.com/acme/infra");
	CHECK(u.kind == Url::Kind::Https && u.url == "https://github.com/acme/infra.git" && u.name == "infra");
	// "git clone <url>" pasted whole
	u = clone::parse_url("git clone --depth 1 git@github.com:acme/mobile.git");
	CHECK(u.ok() && u.name == "mobile" && u.url == "git@github.com:acme/mobile.git");
	// local repositories
	u = clone::parse_url("file:///srv/git/tools.git");
	CHECK(u.kind == Url::Kind::File && u.name == "tools");
	u = clone::parse_url("/srv/git/tools.git/");
	CHECK(u.kind == Url::Kind::File && u.name == "tools");
	u = clone::parse_url("git://example.org/pub/linux.git");
	CHECK(u.kind == Url::Kind::Git && u.name == "linux");
	// not URLs
	CHECK(!clone::parse_url("").ok());
	CHECK(!clone::parse_url("hello world").ok());
	CHECK(!clone::parse_url("https://github.com/").ok());
	CHECK(!clone::parse_url("ftp://example.org/x").ok());
	CHECK(!clone::parse_url("notes.txt").ok());
	// the clipboard
	CHECK(clone::looks_like_url("https://github.com/acme/web-app"));
	CHECK(clone::looks_like_url("git@github.com:acme/web-app.git"));
	CHECK(clone::looks_like_url("gitlab.com/group/api"));
	CHECK(!clone::looks_like_url("example.com/page"));
	CHECK(!clone::looks_like_url("/Users/alice/dev"));
	CHECK(!clone::looks_like_url("some text\nwith lines"));
	CHECK(!clone::looks_like_url("int main() { return 0; }"));
}

void test_folder_names() {
	CHECK(clone::folder_name("web-app") == "web-app");
	CHECK(clone::folder_name("My App") == "My-App");
	CHECK(clone::folder_name("tools.git") == "tools");
	CHECK(clone::folder_name("..") == "repo");
	CHECK(clone::folder_name("a/b:c*d") == "a-b-c-d");
	CHECK(clone::folder_name(".github") == "github");
	CHECK(clone::folder_name("") == "repo");
}

void test_progress() {
	auto p = clone::parse_progress_line("Receiving objects:  45% (450/1000), 1.20 MiB | 2.30 MiB/s");
	CHECK(p && p->phase == "Receiving objects" && p->percent == 45 && p->detail == "450/1000, 1.20 MiB | 2.30 MiB/s");
	CHECK(p && p->fraction > 0.10 && p->fraction < 0.80);
	p = clone::parse_progress_line("Resolving deltas: 100% (3/3), done.");
	CHECK(p && p->phase == "Resolving deltas" && p->percent == 100 && p->detail == "3/3" && p->fraction > 0.94 && p->fraction <= 0.95 + 1e-9);
	p = clone::parse_progress_line("remote: Enumerating objects: 1234, done.");
	CHECK(p && p->phase == "Enumerating objects" && p->percent == -1 && p->detail == "1234");
	p = clone::parse_progress_line("remote: Compressing objects:  50% (5/10)");
	CHECK(p && p->phase == "Compressing objects" && p->percent == 50);
	p = clone::parse_progress_line("Cloning into 'web-app'...");
	CHECK(p && p->phase == "Cloning");
	CHECK(!clone::parse_progress_line("fatal: repository 'x' not found"));
	CHECK(!clone::parse_progress_line("warning: You appear to have cloned an empty repository."));

	// a stream: \r while a phase moves, \n at its end, chunks cut anywhere
	clone::ProgressParser parser;
	const std::string stream = "Cloning into 'app'...\nremote: Enumerating objects: 10, done.\nRecei" "ving objects:  10% (1/10)\rReceiving objects:  60% (6/10), 1.00 KiB | 2.00 KiB/s\r"
							   "Receiving objects: 100% (10/10), 2.00 KiB | 2.00 KiB/s, done.\nResolving deltas:  50% (1/2)\rResolving deltas: 100% (2/2), done.\n"
							   "warning: redirecting to https://example.org/app.git/\n";
	double last = 0.0;
	bool monotonic = true;
	for (size_t i = 0; i < stream.size(); i += 7) {
		parser.feed(std::string_view(stream).substr(i, 7));
		if (parser.progress().fraction + 1e-9 < last) monotonic = false;
		last = parser.progress().fraction;
	}
	CHECK(monotonic);
	CHECK(parser.progress().phase == "Resolving deltas" && parser.progress().percent == 100);
	CHECK(parser.messages() == "warning: redirecting to https://example.org/app.git/\n");
	// a submodule starts its phases again: the whole never goes back
	parser.feed("Receiving objects:  5% (1/20)\r");
	CHECK(parser.progress().fraction >= last);
}

void test_errors() {
	using clone::Error;
	CHECK(clone::classify("", 0).kind == Error::None);
	CHECK(clone::classify("fatal: destination path 'app' already exists and is not an empty directory.\n", 128).kind == Error::Exists);
	CHECK(clone::classify("remote: Repository not found.\nfatal: repository 'https://github.com/acme/nope.git/' not found\n", 128).kind == Error::NotFound);
	CHECK(clone::classify("fatal: '/tmp/nope' does not appear to be a git repository\nfatal: Could not read from remote repository.\n", 128).kind == Error::NotFound);
	CHECK(clone::classify("git@github.com: Permission denied (publickey).\nfatal: Could not read from remote repository.\n", 128).kind == Error::Auth);
	CHECK(clone::classify("fatal: could not read Username for 'https://github.com': terminal prompts disabled\n", 128).kind == Error::Auth);
	CHECK(clone::classify("remote: HTTP Basic: Access denied\nfatal: Authentication failed for 'https://gitlab.com/x/y.git/'\n", 128).kind == Error::Auth);
	CHECK(clone::classify("Host key verification failed.\nfatal: Could not read from remote repository.\n", 128).kind == Error::Auth);
	CHECK(clone::classify("warning: Could not find remote branch nope to clone.\nfatal: Remote branch nope not found in upstream origin\n", 128).kind == Error::Branch);
	CHECK(clone::classify("fatal: unable to access 'https://nohost.invalid/x.git/': Could not resolve host: nohost.invalid\n", 128).kind == Error::Network);
	CHECK(clone::classify("", -1).kind == Error::NoGit);
	const clone::Failure f = clone::classify("fatal: something odd happened\n", 1);
	CHECK(f.kind == Error::Other && f.message == "fatal: something odd happened");
	// git's own line is kept under the explanation
	CHECK(clone::classify("fatal: Authentication failed for 'https://gitlab.com/x/y.git/'\n", 128).message.find("fatal: Authentication failed") != std::string::npos);
}

const char* kGhRest = R"([
 {"full_name":"acme/web-app","name":"web-app","owner":{"login":"acme"},"description":"The web app","private":true,"fork":false,"archived":false,
  "pushed_at":"2026-12-01T10:00:00Z","ssh_url":"git@github.com:acme/web-app.git","clone_url":"https://github.com/acme/web-app.git","default_branch":"develop"},
 {"full_name":"alice/dotfiles","name":"dotfiles","owner":{"login":"alice"},"description":null,"private":false,"fork":true,
  "pushed_at":"2026-12-09T08:00:00Z","ssh_url":"git@github.com:alice/dotfiles.git","clone_url":"https://github.com/alice/dotfiles.git","default_branch":"main"},
 {"full_name":"acme/infra","name":"infra","owner":{"login":"acme"},"private":true,"pushed_at":"2026-11-01T00:00:00Z"}
])";

const char* kGhGraphql = R"([{"fullName":"acme/mobile","name":"mobile","owner":{"login":"acme"},"description":"Apps","isPrivate":true,"isFork":false,
 "isArchived":false,"updatedAt":"2026-12-05T00:00:00Z","url":"https://github.com/acme/mobile","defaultBranch":"main"}])";

const char* kGlab = R"([
 {"id":1,"path":"api","name":"API","path_with_namespace":"platform/backend/api","namespace":{"full_path":"platform/backend"},"description":"REST API",
  "visibility":"internal","last_activity_at":"2026-12-08T12:00:00.000Z","ssh_url_to_repo":"git@code.acme.io:platform/backend/api.git",
  "http_url_to_repo":"https://code.acme.io/platform/backend/api.git","default_branch":"main","archived":false},
 {"id":2,"path":"site","path_with_namespace":"alice/site","namespace":{"full_path":"alice"},"visibility":"public","last_activity_at":"2026-12-09T12:00:00.000Z",
  "forked_from_project":{"id":9}}
])";

void test_lists() {
	std::vector<clone::Repo> gh = clone::parse_github(kGhRest);
	CHECK(gh.size() == 3);
	if (gh.size() == 3) {
		CHECK(gh[0].full == "acme/web-app" && gh[0].owner == "acme" && gh[0].is_private && gh[0].default_branch == "develop");
		CHECK(gh[1].description.empty() && gh[1].fork && !gh[1].is_private);
		CHECK(gh[2].ssh_url == "git@github.com:acme/infra.git" && gh[2].https_url == "https://github.com/acme/infra.git");
	}
	clone::sort_recent(gh);
	CHECK(!gh.empty() && gh[0].full == "alice/dotfiles");
	const auto owners = clone::owners(gh);
	CHECK(owners.size() == 2 && owners[0] == "acme");
	CHECK(clone::filter(gh, "web", "").size() == 1);
	CHECK(clone::filter(gh, "", "acme").size() == 2);
	CHECK(clone::filter(gh, "ACME app", "").size() == 1);
	CHECK(clone::filter(gh, "infra", "alice").empty());

	const std::vector<clone::Repo> search = clone::parse_github(kGhGraphql);
	CHECK(search.size() == 1 && search[0].full == "acme/mobile" && search[0].https_url == "https://github.com/acme/mobile.git" && search[0].is_private);

	const std::vector<clone::Repo> gl = clone::parse_gitlab(kGlab, "code.acme.io");
	CHECK(gl.size() == 2);
	if (gl.size() == 2) {
		CHECK(gl[0].name == "api" && gl[0].owner == "platform/backend" && gl[0].is_private && gl[0].host == "code.acme.io");
		CHECK(gl[1].fork && !gl[1].is_private && gl[1].ssh_url == "git@code.acme.io:alice/site.git");
	}
	CHECK(clone::parse_github("not json").empty());
	CHECK(clone::parse_gitlab("{\"message\":\"401 Unauthorized\"}").empty());

	// the argv
	auto a = clone::list_argv(ci::Forge::GitHub, "github.com", "", "");
	CHECK(a.size() == 3 && a[0] == "gh" && a[1] == "api" && a[2].starts_with("user/repos?"));
	a = clone::list_argv(ci::Forge::GitHub, "github.com", "pay", "acme");
	CHECK(a.size() > 5 && a[1] == "search" && a[3] == "pay" && a[5] == "acme");
	a = clone::list_argv(ci::Forge::GitHub, "ghe.acme.io", "", "");
	CHECK(a.size() == 5 && a[2] == "--hostname" && a[3] == "ghe.acme.io");
	a = clone::list_argv(ci::Forge::GitLab, "code.acme.io", "back end", "");
	CHECK(a.size() == 5 && a[0] == "glab" && a[4].find("membership=true") != std::string::npos && a[4].find("search=back%20end") != std::string::npos);
}

void test_ago_and_branches() {
	const long long now = 1765360800; // 2025-12-10T10:00:00Z
	CHECK(clone::ago("2025-12-10T09:59:30Z", now) == "just now");
	CHECK(clone::ago("2025-12-10T09:15:00Z", now) == "45 min ago");
	CHECK(clone::ago("2025-12-10T07:00:00.000Z", now) == "3 h ago");
	CHECK(clone::ago("2025-12-10T09:00:00+02:00", now) == "3 h ago");
	CHECK(clone::ago("2025-12-09T06:00:00Z", now) == "yesterday");
	CHECK(clone::ago("2025-12-01T10:00:00Z", now) == "9 days ago");
	CHECK(clone::ago("2025-03-12T10:00:00Z", now) == "12 Mar 2025");
	CHECK(clone::ago("", now).empty());
	std::string def;
	const auto names = clone::parse_ls_remote("ref: refs/heads/develop\tHEAD\nabc\tHEAD\nabc\trefs/heads/main\ndef\trefs/heads/develop\n"
											  "123\trefs/heads/feature/x\n", def);
	CHECK(def == "develop" && names.size() == 3 && names[0] == "develop" && names[1] == "feature/x");
}

void test_argv() {
	clone::Options o;
	o.url = "git@github.com:acme/app.git";
	o.dest = fs::path("/work/dev/app");
	o.shallow = true;
	o.submodules = true;
	o.branch = "dev";
	fs::path cwd;
	std::vector<std::string> env;
	auto a = clone::clone_argv(o, cwd, env);
	CHECK(a.front() == "git" && a[1] == "clone" && a[2] == "--progress");
	CHECK(std::find(a.begin(), a.end(), "--depth") != a.end() && std::find(a.begin(), a.end(), "--shallow-submodules") != a.end());
	CHECK(a[a.size() - 2] == o.url && fs::path(a.back()) == o.dest && files::generic(cwd) == "/work/dev");
	CHECK(std::find(env.begin(), env.end(), "GIT_TERMINAL_PROMPT=0") != env.end());
	// through the forge's CLI
	o.via = ci::Forge::GitLab;
	o.via_host = "code.acme.io";
	o.via_full = "platform/app";
	a = clone::clone_argv(o, cwd, env);
	CHECK(a[0] == "glab" && a[3] == "platform/app" && a[5] == "--" && a[6] == "--progress");
	CHECK(std::find(env.begin(), env.end(), "GITLAB_HOST=code.acme.io") != env.end());
	o.via = ci::Forge::GitHub;
	o.via_host = "github.com";
	o.via_full = "acme/app";
	a = clone::clone_argv(o, cwd, env);
	CHECK(a[0] == "gh" && a[3] == "acme/app");
	// a remote destination: the path on that host, run from its parent there
	o.via = ci::Forge::None;
	o.dest = fs::path("ssh://acme-dev/home/alice/dev/app");
	a = clone::clone_argv(o, cwd, env);
	CHECK(a.back() == "/home/alice/dev/app" && files::generic(cwd) == "ssh://acme-dev/home/alice/dev");
}

#ifndef _WIN32
void copy_executable(const fs::path& from, const fs::path& to) {
	std::string text;
	CHECK(files::read(from, text));
	CHECK(files::write(to, text));
	fs::permissions(to, fs::perms::owner_all, fs::perm_options::replace);
}
#endif

void test_end_to_end(const fs::path& tmp) {
	// a bare repository with a submodule-free history of two commits
	fixture::make_repo(tmp / "src", 30, "clone");
	fixture::git(tmp, { "clone", "-q", "--bare", files::generic(tmp / "src"), files::generic(tmp / "remotes" / "web-app.git") });
	const std::string url = "file://" + files::generic(tmp / "remotes" / "web-app.git");
	clone::Options o;
	o.url = url;
	o.dest = tmp / "dev" / "nested" / "web-app"; // its parents are made
	o.shallow = true;
	clone::Progress last;
	clone::Job::Result r = clone::run(o, &last);
	CHECK(r.ok);
	if (!r.ok) std::fprintf(stderr, "  clone failed: %s\n", r.failure.message.c_str());
	CHECK(fs::exists(o.dest / "README.md") && fs::exists(o.dest / ".git"));
	CHECK(!last.phase.empty());
	CHECK(fixture::git(o.dest, { "rev-list", "--count", "HEAD" }).out == "1\n"); // shallow
	// its branches, by git ls-remote
	{
		fixture::git(tmp / "src", { "branch", "feature/login" });
		fixture::git(tmp / "src", { "push", "-q", files::generic(tmp / "remotes" / "web-app.git"), "feature/login" });
		std::string def, error;
		const auto names = clone::branches(url, ci::Forge::None, "", "", def, error);
		CHECK(error.empty() && def == "main" && names.size() == 2 && !names.empty() && names[0] == "main");
		clone::branches("file://" + files::generic(tmp / "remotes" / "nope.git"), ci::Forge::None, "", "", def, error);
		CHECK(!error.empty());
	}
	// again into the same folder: refused before git runs
	r = clone::run(o, nullptr);
	CHECK(!r.ok && r.failure.kind == clone::Error::Exists);
	// a repository that is not there
	o.url = "file://" + files::generic(tmp / "remotes" / "nope.git");
	o.dest = tmp / "dev" / "nope";
	r = clone::run(o, nullptr);
	CHECK(!r.ok && r.failure.kind == clone::Error::NotFound);
	CHECK(!fs::exists(o.dest));
	// a branch that is not there
	o.url = url;
	o.branch = "nope";
	o.dest = tmp / "dev" / "branch";
	r = clone::run(o, nullptr);
	CHECK(!r.ok && r.failure.kind == clone::Error::Branch);
	// cancelled at once: the process stops, nothing is left
	{
		o.branch.clear();
		o.dest = tmp / "dev" / "cancelled";
		clone::Job job;
		std::mutex m;
		std::condition_variable cv;
		bool done = false;
		clone::Job::Result got;
		job.start(o, {}, [&](const clone::Job::Result& res) {
			std::lock_guard lock(m);
			got = res;
			done = true;
			cv.notify_all();
		});
		job.cancel();
		std::unique_lock lock(m);
		cv.wait_for(lock, std::chrono::seconds(30), [&] { return done; });
		CHECK(done);
		// a clone this small may finish before the signal: either way nothing half-made remains
		CHECK(got.ok || (got.failure.kind == clone::Error::Cancelled && !fs::exists(o.dest)));
	}

#ifndef _WIN32
	// through the forge's CLI (a fake gh, a fake glab): their lists and their `repo clone`
	const fs::path bin = tmp / "bin";
	fs::create_directories(bin);
	copy_executable(fs::path(FAKES_DIR) / "fake_forge_repos.py", bin / "gh");
	copy_executable(fs::path(FAKES_DIR) / "fake_forge_repos.py", bin / "glab");
	const std::string old_path = std::getenv("PATH") ? std::getenv("PATH") : "";
	setenv("PATH", (files::generic(bin) + ":" + old_path).c_str(), 1);
	setenv("FAKE_CLONE_SOURCE", files::generic(tmp / "remotes").c_str(), 1);
	setenv("FAKE_FORGE_LOG", files::generic(tmp / "forge.log").c_str(), 1);
	std::string error;
	std::vector<clone::Repo> repos = clone::fetch(ci::Forge::GitHub, "github.com", "", "", error);
	CHECK(error.empty() && repos.size() == 8);
	CHECK(!repos.empty() && repos[0].full == "acme/billing-service"); // the most recent push first
	repos = clone::fetch(ci::Forge::GitHub, "github.com", "web", "acme", error);
	CHECK(repos.size() == 1 && !repos.empty() && repos[0].full == "acme/web-app");
	repos = clone::fetch(ci::Forge::GitLab, "code.acme.io", "infra", "", error);
	CHECK(repos.size() == 1 && !repos.empty() && repos[0].host == "code.acme.io" && repos[0].owner == "acme");
	std::string log;
	files::read(tmp / "forge.log", log);
	CHECK(log.find("glab api --hostname code.acme.io projects?membership=true") != std::string::npos);

	o = {};
	o.via = ci::Forge::GitHub;
	o.via_host = "github.com";
	o.via_full = "acme/web-app";
	o.dest = tmp / "dev" / "via-gh";
	clone::Progress p;
	r = clone::run(o, &p);
	CHECK(r.ok && fs::exists(o.dest / "README.md"));
	o.via_full = "acme/missing";
	o.dest = tmp / "dev" / "via-gh-missing";
	r = clone::run(o, nullptr);
	CHECK(!r.ok && r.failure.kind == clone::Error::NotFound);
	setenv("PATH", old_path.c_str(), 1);
#endif
}

} // namespace

int main() {
	test_urls();
	test_folder_names();
	test_progress();
	test_errors();
	test_lists();
	test_ago_and_branches();
	test_argv();
	const fs::path tmp = fs::temp_directory_path() / ("odin-clone-test-" + std::to_string(static_cast<long long>(std::time(nullptr))));
	test_end_to_end(tmp);
	std::error_code error;
	fs::remove_all(tmp, error);
	std::printf("unit_clone: %d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
