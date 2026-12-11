// The routines' background service: its logic (permission prompts nobody is there to answer, the
// daily cap, polled pipelines, docker events, notifications) and its autostart files (written to a
// temporary folder: nothing is registered with the system).
#include "claude/approval_rules.hpp"
#include "core/brand.hpp"
#include "core/files.hpp"
#include "core/ipc.hpp"
#include "core/json.hpp"
#include "core/process.hpp"
#include "daemon/autostart.hpp"
#include "daemon/daemon_model.hpp"
#include "inbox/inbox_model.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <map>
#include <filesystem>
#include <string>
#include <thread>
#ifndef _WIN32
#include <csignal>
#include <unistd.h>
#endif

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

namespace fs = std::filesystem;
using namespace ed;
using namespace ed::daemon;

void set_env(const char* name, const std::string& value) {
#ifdef _WIN32
	_putenv_s(name, value.c_str());
#else
	::setenv(name, value.c_str(), 1);
#endif
}

claude::ApprovalRule rule(const std::string& text, bool allow) {
	claude::ApprovalRule r;
	claude::parse_rule(text, r.tool, r.spec);
	r.decision = allow ? claude::ApprovalRule::Decision::Allow : claude::ApprovalRule::Decision::Deny;
	r.id = text;
	return r;
}

void test_decide() {
	std::string why;
	HeadlessAsk ask;
	ask.cwd = fs::temp_directory_path();
	// nobody answers a question
	ask.tool = "AskUserQuestion";
	ask.input = Json::object();
	CHECK(decide({}, ask, why) == Verdict::Deny);
	CHECK(why.find("request_approval") != std::string::npos);
	// a draft never edits, whatever the rules say
	ask.tool = "Edit";
	ask.draft = true;
	ask.input = Json::object({ { "file_path", (ask.cwd / "a.go").string() } });
	CHECK(decide({ rule("Edit", true) }, ask, why) == Verdict::Deny);
	CHECK(why.find("draft") != std::string::npos);
	// a run may edit; with no rule the user decides (the inbox)
	ask.draft = false;
	CHECK(decide({}, ask, why) == Verdict::Ask);
	CHECK(decide({ rule("Edit", true) }, ask, why) == Verdict::Allow);
	// a rule allows its commands
	ask.tool = "Bash";
	ask.input = Json::object({ { "command", "go test ./..." } });
	CHECK(decide({ rule("Bash(go test:*)", true) }, ask, why) == Verdict::Allow);
	CHECK(decide({ rule("Bash(go test:*)", false) }, ask, why) == Verdict::Deny);
	CHECK(decide({ rule("Bash(npm run build)", true) }, ask, why) == Verdict::Ask);
	// a dangerous command is never allowed by a rule
	ask.input = Json::object({ { "command", "git push --force origin main" } });
	CHECK(decide({ rule("Bash(git push:*)", true) }, ask, why) == Verdict::Ask);
	ask.input = Json::object({ { "command", "go test ./... && git reset --hard HEAD~1" } });
	CHECK(decide({ rule("Bash(go test:*)", true) }, ask, why) == Verdict::Ask);
}

void test_cap() {
	DailyCap cap(2);
	const int64_t t = 1'800'000'000;
	CHECK(cap.allows(t));
	cap.add(t);
	CHECK(cap.allows(t + 1));
	cap.add(t + 10);
	CHECK(!cap.allows(t + 20));
	CHECK(cap.used(t + 20) == 2);
	CHECK(cap.allows(t + 24 * 3600 + 11)); // a day later
	DailyCap none(0);
	for (int i = 0; i < 100; ++i) none.add(t + i);
	CHECK(none.allows(t + 100));
	// kept across restarts
	DailyCap again(2);
	again.load(cap.to_json());
	CHECK(!again.allows(t + 20));
}

ci::Node pipeline(long long id, ci::Status status) {
	ci::Node p;
	p.kind = ci::Node::Kind::Pipeline;
	p.id = id;
	p.status = status;
	p.url = "https://gitlab.example.com/g/api/-/pipelines/" + std::to_string(id);
	p.ref = "feature/x";
	return p;
}

void test_pipelines() {
	const ci::Node running = pipeline(10, ci::Status::Running);
	const ci::Node failed = pipeline(10, ci::Status::Failed);
	// the first look is no news
	CHECK(pipeline_news(std::nullopt, failed).empty());
	// seen running, now failed
	CHECK(pipeline_news(Seen{ 10, ci::Status::Running }, failed) == "pipeline_failed");
	// seen failed already: told once
	CHECK(pipeline_news(Seen{ 10, ci::Status::Failed }, failed).empty());
	// a new one that already ended (it ran between two looks)
	CHECK(pipeline_news(Seen{ 9, ci::Status::Success }, pipeline(11, ci::Status::Success)) == "pipeline_passed");
	// still running: nothing yet
	CHECK(pipeline_news(Seen{ 9, ci::Status::Success }, running).empty());
	// canceled is neither
	CHECK(pipeline_news(Seen{ 10, ci::Status::Running }, pipeline(10, ci::Status::Canceled)).empty());

	// its variables, with the failed job
	ci::Node p = failed;
	ci::Node stage;
	stage.kind = ci::Node::Kind::Stage;
	stage.name = "test";
	stage.status = ci::Status::Failed;
	ci::Node job;
	job.kind = ci::Node::Kind::Job;
	job.name = "unit";
	job.stage = "test";
	job.id = 77;
	job.project = 5;
	job.status = ci::Status::Failed;
	stage.children.push_back(job);
	p.children.push_back(stage);
	const auto vars = pipeline_vars(p, "/r/api", "api", "feature/x");
	CHECK(vars.at("pipeline.id") == "10");
	CHECK(vars.at("pipeline.status") == "failed");
	CHECK(vars.at("failed.job") == "unit");
	CHECK(vars.at("failed.job_id") == "77");
	CHECK(vars.at("failed.project") == "5");
	CHECK(vars.at("repo.name") == "api");
	CHECK(vars.at("pipeline.verdict") == "failed in unit");
}

void test_docker() {
	std::map<std::string, std::string> vars;
	auto ev = [](const std::string& action, const std::string& code) {
		return Json::object({ { "Type", "container" }, { "Action", action },
			{ "Actor", Json::object({ { "ID", "abc" }, { "Attributes", Json::object({ { "name", "api-1" }, { "image", "api:dev" }, { "exitCode", code },
										   { "com.docker.compose.project", "shop" }, { "com.docker.compose.service", "api" } }) } }) } });
	};
	CHECK(container_signal(ev("health_status: unhealthy", ""), vars) == "container_unhealthy");
	CHECK(vars["container.name"] == "api-1");
	CHECK(vars["container.project"] == "shop");
	CHECK(container_signal(ev("die", "1"), vars) == "container_exited");
	CHECK(vars["container.exit_code"] == "1");
	CHECK(container_signal(ev("die", "0"), vars).empty());   // a clean stop
	CHECK(container_signal(ev("die", "137"), vars).empty()); // docker stop's kill
	CHECK(container_signal(ev("start", ""), vars).empty());
	CHECK(container_signal(ev("health_status: healthy", ""), vars).empty());
	CHECK(container_signal(Json::object({ { "Type", "network" }, { "Action", "die" } }), vars).empty());
}

void test_notification() {
	const std::vector<std::string> open = { "/Apps/odin-editor", "--open-inbox", "routine:x" };
	const Notification a = notification("\xF0\x9F\xA6\x8A Fixo", "Pipeline doctor \xC2\xB7 pipeline #10", {}, open, "odin://inbox/routine%3Ax", true);
	CHECK(!a.argv.empty());
#if defined(__APPLE__)
	CHECK(a.argv.front() == "terminal-notifier");
	bool execute = false;
	for (size_t i = 0; i + 1 < a.argv.size(); ++i) execute = execute || (a.argv[i] == "-execute" && a.argv[i + 1].find("--open-inbox") != std::string::npos);
	CHECK(execute);
	const Notification b = notification("t", "say \"hi\"", {}, open, "", false);
	CHECK(b.argv.front() == "osascript");
	CHECK(b.argv.back().find("\\\"hi\\\"") != std::string::npos);
#elif defined(_WIN32)
	CHECK(a.argv.front() == "powershell");
	CHECK(a.argv.back().find("odin://inbox/routine%3Ax") != std::string::npos);
#else
	CHECK(a.argv.front() == "notify-send");
	CHECK(a.waits_for_action);
#endif
	CHECK(inbox_id_of_url("customeditor://inbox/routine%3Akey%23name%3Ad1-2") == "routine:key#name:d1-2");
	CHECK(inbox_id_of_url("customeditor://inbox/abc/") == "abc"); // a notification of before the rename
	CHECK(inbox_id_of_url("odin://inbox/routine%3Akey%23name%3Ad1-2") == "routine:key#name:d1-2");
	CHECK(inbox_id_of_url("odin://inbox/abc/") == "abc");
	CHECK(inbox_id_of_url("odin://other/abc").empty());
	CHECK(inbox_id_of_url("https://example.com").empty());
}

void test_inbox_json() {
	inbox::Item it;
	it.id = "dapproval:1-2";
	it.kind = "approval";
	it.title = "Deploy?";
	it.who = "Maestro";
	it.time = 42;
	it.data = Json::object({ { "daemon", true }, { "actions", Json::array({ Json("Approve") }) } });
	inbox::Item back;
	CHECK(inbox::from_json(inbox::to_json(it), back));
	CHECK(back.id == it.id && back.kind == "approval" && back.title == "Deploy?" && back.time == 42);
	CHECK(back.data["daemon"].as_bool());
	CHECK(!inbox::from_json(Json::object({ { "title", "no id" } }), back));
}

void test_files(const fs::path& tmp) {
	// settings
	Settings s = load_settings();
	CHECK(s.daily_cap == 30 && !s.paused);
	s.daily_cap = 5;
	s.paused = true;
	CHECK(save_settings(s));
	const Settings r = load_settings();
	CHECK(r.daily_cap == 5 && r.paused);
	CHECK(info_file().parent_path() == dir());
	CHECK(dir().string().find(tmp.string()) == 0);

	// the autostart, written to a folder of its own (nothing registered)
	const fs::path out = tmp / "autostart";
	set_env(brand::env_name(autostart::kDirEnv).c_str(), out.string());
	CHECK(autostart::dry_run());
	CHECK(!autostart::status().installed);
	std::string error;
	CHECK(autostart::install("/Applications/Odin/odin-editor", error));
	CHECK(error.empty());
	CHECK(autostart::status().installed);
	std::string text;
	CHECK(files::read(autostart::file_path(), text));
	CHECK(text.find("--daemon") != std::string::npos);
#if defined(__APPLE__)
	CHECK(autostart::file_path().filename() == "com.odin-editor.daemon.plist");
	CHECK(text.find("<key>SuccessfulExit</key>") != std::string::npos);
	CHECK(text.find("<string>/Applications/Odin/odin-editor</string>") != std::string::npos);
	CHECK(text.find("<key>RunAtLoad</key>") != std::string::npos);
#elif !defined(_WIN32)
	CHECK(text.find("Restart=on-failure") != std::string::npos);
	CHECK(text.find("ExecStart=/Applications/Odin/odin-editor --daemon") != std::string::npos); // quoted only with a space
#endif
	CHECK(autostart::uninstall(error));
	CHECK(!autostart::status().installed);
	CHECK(!fs::exists(autostart::file_path()));

	// installed by Custom Editor (before the rename): installed again under the new name, the old one removed
#ifndef _WIN32
	CHECK(!autostart::migrate_legacy("/Applications/Odin/odin-editor", error)); // nothing to do
	CHECK(files::write(autostart::legacy_file_path(), "the old service"));
#if defined(__APPLE__)
	CHECK(autostart::legacy_file_path().filename() == "com.custom-editor.daemon.plist");
#else
	CHECK(autostart::legacy_file_path().filename() == "custom-editor-daemon.service");
#endif
	CHECK(autostart::migrate_legacy("/Applications/Odin/odin-editor", error));
	CHECK(fs::exists(autostart::file_path()) && !fs::exists(autostart::legacy_file_path()));
	CHECK(files::read(autostart::file_path(), text) && text.find("/Applications/Odin/odin-editor") != std::string::npos);
	CHECK(!autostart::migrate_legacy("/Applications/Odin/odin-editor", error)); // once
	CHECK(autostart::uninstall(error) && !fs::exists(autostart::file_path()));
#endif

	// the files themselves (pure)
	CHECK(autostart::launch_agent_plist("/a&b/odin-editor", "/l.log").find("/a&amp;b/odin-editor") != std::string::npos);
	const auto task = autostart::schtasks_create("C:/Apps/odin-editor.exe");
	CHECK(task.size() > 4 && task[0] == "schtasks");
	bool tr = false;
	for (size_t i = 0; i + 1 < task.size(); ++i) tr = tr || (task[i] == "/TR" && task[i + 1] == "\"C:/Apps/odin-editor.exe\" --daemon");
	CHECK(tr);
}

// Process::spawn_detached: a session of its own, out of the editor's process group, the
// editor's IPC variables not inherited, output to the log, and not a child of the caller
void test_spawn_detached(const fs::path& tmp) {
#ifndef _WIN32
	set_env("ODIN_IPC", "/should/not/leak");
	set_env("ODIN_SESSION", "s1");
	set_env("CUSTOM_EDITOR_IPC", "/should/not/leak");
	set_env("CUSTOM_EDITOR_SESSION", "s1");
	const fs::path out = tmp / "detached.txt";
	const fs::path log = tmp / "detached.log";
	const std::string script = "echo \"sid=$(ps -o sess= -p $$ 2>/dev/null) pgid=$(ps -o pgid= -p $$) ppid=$PPID ipc=${ODIN_IPC:-${CUSTOM_EDITOR_IPC:-none}} "
							   "session=${ODIN_SESSION:-${CUSTOM_EDITOR_SESSION:-none}}\" > \"$0.tmp\"; mv \"$0.tmp\" \"$0\"; echo logged";
	const long long pid = Process::spawn_detached({ "/bin/sh", "-c", script, out.string() }, tmp, log, ipc::session_env_names());
	CHECK(pid > 0);
	std::string text;
	for (int i = 0; i < 100 && !files::read(out, text); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
	CHECK(text.find("ipc=none") != std::string::npos);
	CHECK(text.find("session=none") != std::string::npos);
	// its own process group and session (setsid), not the test's
	const size_t g = text.find("pgid=");
	CHECK(g != std::string::npos);
	if (g != std::string::npos) CHECK(std::atoll(text.c_str() + g + 5) != static_cast<long long>(::getpgrp()));
	const size_t sid = text.find("sid=");
	if (sid != std::string::npos && std::atoll(text.c_str() + sid + 4) > 0) CHECK(std::atoll(text.c_str() + sid + 4) != static_cast<long long>(::getsid(0)));
	// adopted by init / launchd, not this process's child
	CHECK(text.find("ppid=" + std::to_string(static_cast<long long>(::getpid())) + " ") == std::string::npos);
	std::string logged;
	for (int i = 0; i < 40 && (!files::read(log, logged) || logged.empty()); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
	CHECK(logged.find("logged") != std::string::npos);
	// a program that is not there
	CHECK(Process::spawn_detached({ "no-such-program-xyz" }, tmp) == 0);
	brand::unset_env(ipc::kEndpointName);
	brand::unset_env(ipc::kSessionName);
#else
	(void)tmp;
#endif
}

} // namespace

int main() {
	const fs::path tmp = fs::temp_directory_path() / ("ced-daemon-test-" + std::to_string(static_cast<long long>(std::time(nullptr))));
	fs::create_directories(tmp);
	// never the user's files
	set_env("XDG_CONFIG_HOME", (tmp / "config").string());
	set_env("APPDATA", (tmp / "config").string());
	set_env("HOME", (tmp / "home").string());
	test_decide();
	test_cap();
	test_pipelines();
	test_docker();
	test_notification();
	test_inbox_json();
	test_files(tmp);
	test_spawn_detached(tmp);
	std::error_code ec;
	fs::remove_all(tmp, ec);
	std::printf("%d checks, %d failed\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
