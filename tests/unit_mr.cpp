// The New Merge Request sheet's pure side (src/ci/mr_new): titles, templates, the target chosen,
// the glab / gh arguments (quotes, newlines, Windows paths), what the forge answers. The arguments
// are also handed to fake glab / gh scripts (POSIX) that record what they received: nothing
// reaches a real GitLab / GitHub.
#include "ci/mr_new.hpp"
#include "core/files.hpp"
#include "core/json.hpp"
#include "core/process.hpp"

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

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
using ci::Forge;

bool has(const std::vector<std::string>& v, const std::string& x) { return std::find(v.begin(), v.end(), x) != v.end(); }
// the value after a flag
std::string after(const std::vector<std::string>& v, const std::string& flag) {
	const auto it = std::find(v.begin(), v.end(), flag);
	return it == v.end() || it + 1 == v.end() ? std::string("<none>") : *(it + 1);
}

void test_titles() {
	CHECK(ci::ticket_of("feature/ISSUE-1234-add-login") == "ISSUE-1234");
	CHECK(ci::ticket_of("ABC-9: fix it") == "ABC-9");
	CHECK(ci::ticket_of("fix/null-pointer") == "");
	CHECK(ci::ticket_of("utf-8 handling") == "");
	CHECK(ci::title_from_branch("feature/ISSUE-1234-add-login") == "ISSUE-1234 Add login");
	CHECK(ci::title_from_branch("fix/null_pointer") == "Null pointer");
	CHECK(ci::title_from_branch("ISSUE-7") == "ISSUE-7");
	CHECK(ci::default_title("feature/ISSUE-1234-add-login", "add the login form") == "ISSUE-1234 add the login form");
	CHECK(ci::default_title("feature/ISSUE-1234-add-login", "ISSUE-1234: add the login form") == "ISSUE-1234: add the login form");
	CHECK(ci::default_title("fix/typo", "") == "Typo");
	CHECK(ci::default_title("fix/typo", "fix: a typo in the README") == "fix: a typo in the README");
}

void test_templates(const fs::path& dir) {
	std::error_code ec;
	fs::remove_all(dir, ec);
	fs::create_directories(dir / ".gitlab" / "merge_request_templates", ec);
	files::write(dir / ".gitlab" / "merge_request_templates" / "Default.md", "## What\n<!-- say what -->\n\n\n\n## Why\n");
	files::write(dir / ".gitlab" / "merge_request_templates" / "Bug_fix.md", "## Bug\n");
	files::write(dir / ".gitlab" / "merge_request_templates" / "notes.txt", "not a template");
	auto gl = ci::find_templates(dir, Forge::GitLab);
	CHECK(gl.size() == 2);
	CHECK(!gl.empty() && gl[0].name == "Default" && gl[0].preferred);
	CHECK(gl.size() == 2 && gl[1].name == "Bug fix" && !gl[1].preferred);
	CHECK(ci::find_templates(dir, Forge::GitHub).empty());

	fs::create_directories(dir / ".github" / "PULL_REQUEST_TEMPLATE", ec);
	files::write(dir / ".github" / "pull_request_template.md", "# Summary\n");
	files::write(dir / ".github" / "PULL_REQUEST_TEMPLATE" / "feature.md", "# Feature\n");
	auto gh = ci::find_templates(dir, Forge::GitHub);
	CHECK(gh.size() == 2);
	CHECK(!gh.empty() && gh[0].name == "pull request template" && gh[0].preferred);

	const std::string body = "## What\n<!-- hint\nover lines -->\nText  \n\n\n\n## Why\n```\n# not a heading\n```\n### How it was tested\n";
	const auto sections = ci::template_sections(body);
	CHECK(sections.size() == 3);
	CHECK(sections.size() == 3 && sections[0] == "What" && sections[1] == "Why" && sections[2] == "How it was tested");
	const std::string clean = ci::template_body(body);
	CHECK(clean.find("hint") == std::string::npos);
	CHECK(clean.find("Text\n\n## Why") != std::string::npos);
	CHECK(clean.find("\n\n\n") == std::string::npos);
}

void test_target() {
	// the closest base wins; the default on a tie; the source itself never
	CHECK(ci::choose_target("main", { { "main", 12 }, { "develop", 3 } }, "feature/x") == "develop");
	CHECK(ci::choose_target("main", { { "develop", 3 }, { "main", 3 } }, "feature/x") == "main");
	CHECK(ci::choose_target("main", { { "main", -1 }, { "develop", -1 } }, "feature/x") == "main");
	CHECK(ci::choose_target("develop", {}, "develop") == "main");
	CHECK(ci::choose_target("", {}, "feature/x") == "main");
	CHECK(ci::choose_target("main", { { "feature/x", 0 }, { "main", 4 } }, "feature/x") == "main");
	const auto names = ci::branch_names("refs/heads/main\nrefs/heads/feature/a-b\nrefs/remotes/origin/HEAD\nrefs/remotes/origin/main\nrefs/remotes/origin/release/1.2\nrefs/remotes/upstream/dev\n");
	CHECK(names.size() == 4); // main once (local and origin)
	CHECK(has(names, "feature/a-b") && has(names, "release/1.2") && has(names, "dev") && has(names, "main") && !has(names, "HEAD"));
}

const std::string kNasty = "Line \"one\" with 'quotes' & $HOME `ticks` %PATH% ^caret <tag> |pipe\n\n## Two\n- a\\b\\\\c\r\nend";

void test_args() {
	ci::NewMr mr;
	mr.source = "feature/ISSUE-1234-login";
	mr.target = "main";
	mr.title = "ISSUE-1234 \"Login\" & more";
	mr.description = kNasty;
	mr.draft = true;
	mr.squash = true;
	mr.reviewers = { "alice", " bob ", "" };
	mr.assignees = { "alice" };
	mr.labels = { "backend", "needs review" };
	mr.milestone = "v1.2";
	const auto gl = ci::glab_create_args(mr);
	CHECK(gl.size() > 2 && gl[0] == "mr" && gl[1] == "create");
	CHECK(after(gl, "--source-branch") == mr.source);
	CHECK(after(gl, "--target-branch") == "main");
	CHECK(after(gl, "--title") == mr.title);         // one argument, as it is
	CHECK(after(gl, "--description") == kNasty);     // newlines and quotes untouched
	CHECK(after(gl, "--reviewer") == "alice,bob");
	CHECK(after(gl, "--assignee") == "alice");
	CHECK(after(gl, "--label") == "backend,needs review");
	CHECK(after(gl, "--milestone") == "v1.2");
	CHECK(has(gl, "--draft") && has(gl, "--remove-source-branch") && has(gl, "--squash-before-merge") && has(gl, "--yes") && has(gl, "--no-editor"));
	CHECK(!has(ci::glab_create_args(mr, false), "--no-editor"));
	ci::NewMr plain = mr;
	plain.draft = plain.squash = plain.remove_source = false;
	plain.reviewers.clear();
	plain.labels.clear();
	plain.assignees.clear();
	plain.milestone.clear();
	const auto gp = ci::glab_create_args(plain);
	CHECK(!has(gp, "--draft") && !has(gp, "--squash-before-merge") && !has(gp, "--remove-source-branch") && !has(gp, "--reviewer") && !has(gp, "--label") && !has(gp, "--milestone"));

	// GitHub: the body from a file; a Windows path with spaces stays one argument
	const std::string win = "C:\\Users\\Jane Doe\\AppData\\Local\\Temp\\custom-editor-mr-1.md";
	const auto gh = ci::gh_create_args(mr, win, { "-R", "acme/app" });
	CHECK(gh[0] == "pr" && gh[1] == "create");
	CHECK(after(gh, "--body-file") == win);
	CHECK(after(gh, "--base") == "main" && after(gh, "--head") == mr.source);
	CHECK(after(gh, "--title") == mr.title);
	CHECK(after(gh, "-R") == "acme/app");
	CHECK(has(gh, "--draft") && after(gh, "--reviewer") == "alice,bob" && after(gh, "--milestone") == "v1.2");
	CHECK(!has(gh, "--body") && !has(gh, "--squash-before-merge"));

	// the API: the description read from the file, typed fields, the draft in the title
	const auto api = ci::glab_api_create_args(mr, "acme%2Fapp", win, { 7, 9 }, { 7 });
	CHECK(api[0] == "api" && after(api, "--method") == "POST" && api[3] == "projects/acme%2Fapp/merge_requests");
	CHECK(has(api, "description=@" + win));
	CHECK(has(api, "title=Draft: " + mr.title));
	CHECK(has(api, "source_branch=" + mr.source) && has(api, "squash=true") && has(api, "remove_source_branch=true"));
	CHECK(has(api, "reviewer_ids[]=7") && has(api, "reviewer_ids[]=9") && has(api, "assignee_ids[]=7"));
	CHECK(has(api, "labels=backend,needs review"));

	CHECK(ci::glab_inline_ok(kNasty, "/usr/local/bin/glab"));
	CHECK(ci::glab_inline_ok(kNasty, "C:\\Program Files\\glab\\glab.exe"));
	CHECK(!ci::glab_inline_ok(kNasty, "C:\\Users\\x\\scoop\\shims\\glab.CMD"));
	CHECK(ci::glab_inline_ok("one line", "C:\\tools\\glab.bat"));
	CHECK(!ci::glab_inline_ok(std::string(30000, 'x'), "/usr/bin/glab"));
	CHECK(ci::unknown_flag("Error: unknown flag: --no-editor", "--no-editor"));
	CHECK(!ci::unknown_flag("Error: 401 Unauthorized", "--no-editor"));
}

void test_answers() {
	auto c = ci::created_of("Creating merge request for feature into main in acme/app\n\n!42 Login (feature)\n https://gitlab.example.com/acme/app/-/merge_requests/42\n");
	CHECK(c.iid == 42 && c.url == "https://gitlab.example.com/acme/app/-/merge_requests/42");
	c = ci::created_of("https://github.com/acme/app/pull/7\n");
	CHECK(c.iid == 7 && c.url == "https://github.com/acme/app/pull/7");
	CHECK(ci::created_of("nothing here").iid == 0);

	auto people = ci::people_of(*Json::parse(R"([{"id":7,"username":"alice","name":"Alice Smith","state":"active"},{"id":9,"username":"bob","name":"Bob Jones"},
		{"id":3,"username":"zed","name":"Zed","state":"blocked"},{"id":7,"username":"alice","name":"Alice Smith"}])"));
	CHECK(people.size() == 2);
	auto gh_people = ci::people_of(*Json::parse(R"([{"login":"carol","id":5}])"));
	CHECK(gh_people.size() == 1 && gh_people[0].login == "carol" && gh_people[0].id == 5);
	CHECK(ci::initials("Alice Smith") == "AS");
	CHECK(ci::initials("bob") == "BO");
	CHECK(ci::initials("") == "?");
	auto f = ci::filter_people(people, "jo");
	CHECK(f.size() == 1 && f[0].login == "bob");
	f = ci::filter_people(people, "");
	CHECK(f.size() == 2);
	f = ci::filter_people(people, "b");
	CHECK(!f.empty() && f[0].login == "bob");

	CHECK(ci::labels_of(*Json::parse(R"([{"name":"backend","color":"#fff"},{"name":"bug"},{"name":"bug"}])")).size() == 2);
	CHECK(ci::milestones_of(*Json::parse(R"([{"id":1,"title":"v1.2"}])")).size() == 1);

	auto open_gl = ci::existing_mr(*Json::parse(R"([{"iid":12,"title":"Login","state":"opened","source_branch":"feature","target_branch":"main","web_url":"https://gitlab.example.com/acme/app/-/merge_requests/12"}])"), Forge::GitLab);
	CHECK(open_gl && open_gl->iid == 12);
	CHECK(!ci::existing_mr(*Json::parse("[]"), Forge::GitLab));
	auto open_gh = ci::existing_mr(*Json::parse(R"([{"number":7,"title":"Login","state":"OPEN","url":"https://github.com/acme/app/pull/7","headRefName":"feature"}])"), Forge::GitHub);
	CHECK(open_gh && open_gh->iid == 7);
}

void test_ai() {
	const std::string p = ci::ai_prompt("feature/ISSUE-1234-login", "main", "- abc123 add login\n", " src/a.cpp | 3 ++-\n", "## What\n<!-- x -->\n## Why\n");
	CHECK(p.find("ISSUE-1234") != std::string::npos);
	CHECK(p.find("## What") != std::string::npos && p.find("<!--") == std::string::npos);
	CHECK(p.find("TITLE:") != std::string::npos);
	CHECK(p.size() < 12000);
	auto [t, d] = ci::parse_ai_reply("TITLE: ISSUE-1234 Add the login form\n\n## What\nA form.\n");
	CHECK(t == "ISSUE-1234 Add the login form" && d == "## What\nA form.");
	std::tie(t, d) = ci::parse_ai_reply("```markdown\nTitle: \"Fix it\"\n\nBody\n```");
	CHECK(t == "Fix it" && d == "Body");
	std::tie(t, d) = ci::parse_ai_reply("# Fix the thing\nSome text");
	CHECK(t == "Fix the thing" && d == "Some text");
}

#ifndef _WIN32
// a fake glab / gh: each argument on its own record (NUL-separated) in <dir>/argv, the body file
// copied to <dir>/body, a link printed as the real ones print it
void test_fake_cli(const fs::path& dir) {
	std::error_code ec;
	fs::remove_all(dir, ec);
	fs::create_directories(dir, ec);
	const fs::path glab = dir / "glab", gh = dir / "gh";
	const std::string record = std::string("out=\"") + dir.string() + "\"\n: > \"$out/argv\"\nfor a in \"$@\"; do printf '%s\\0' \"$a\" >> \"$out/argv\"; done\n";
	files::write(glab, "#!/bin/sh\n" + record + "echo '!42 Login (feature)'\necho ' https://gitlab.example.com/acme/app/-/merge_requests/42'\n");
	files::write(gh, "#!/bin/sh\n" + record +
		"prev=''\nfor a in \"$@\"; do if [ \"$prev\" = '--body-file' ]; then cat \"$a\" > \"$out/body\"; fi; prev=\"$a\"; done\n"
		"echo 'https://github.com/acme/app/pull/7'\n");
	fs::permissions(glab, fs::perms::owner_all, fs::perm_options::add, ec);
	fs::permissions(gh, fs::perms::owner_all, fs::perm_options::add, ec);
	auto recorded = [&] {
		std::string raw;
		files::read(dir / "argv", raw);
		std::vector<std::string> out;
		size_t s = 0;
		for (size_t z; (z = raw.find('\0', s)) != std::string::npos; s = z + 1) out.push_back(raw.substr(s, z - s));
		return out;
	};
	ci::NewMr mr;
	mr.source = "feature/ISSUE-1234-login";
	mr.target = "main";
	mr.title = "ISSUE-1234 \"Login\" & $(rm -rf /)";
	mr.description = kNasty;
	mr.reviewers = { "alice" };

	std::vector<std::string> argv{ glab.string() };
	for (const std::string& a : ci::glab_create_args(mr)) argv.push_back(a);
	ProcessResult r = Process::run(argv, dir);
	CHECK(r.started && r.exit_code == 0);
	auto got = recorded();
	CHECK(got == ci::glab_create_args(mr)); // every argument arrives byte for byte
	CHECK(after(got, "--description") == kNasty);
	CHECK(ci::created_of(r.out).iid == 42);

	const fs::path body = dir / "body file.md"; // a space in the path
	files::write(body, mr.description);
	argv = { gh.string() };
	for (const std::string& a : ci::gh_create_args(mr, body.string(), { "-R", "acme/app" })) argv.push_back(a);
	r = Process::run(argv, dir);
	CHECK(r.started && r.exit_code == 0);
	std::string copied;
	files::read(dir / "body", copied);
	CHECK(copied == kNasty);
	CHECK(after(recorded(), "--title") == mr.title);
	CHECK(ci::created_of(r.out).iid == 7);
}
#endif

} // namespace

int main() {
	std::error_code ec;
	const fs::path dir = fs::temp_directory_path(ec) / "custom_editor_mr_tests";
	test_titles();
	test_templates(dir / "repo");
	test_target();
	test_args();
	test_answers();
	test_ai();
#ifndef _WIN32
	test_fake_cli(dir / "fake");
#endif
	fs::remove_all(dir, ec);
	std::printf("%d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
