// Odin's output condenser (src/condense, docs/plans/native-intelligence.md N5): every filter on its golden
// files (tests/fixtures/condense/<name>.cmd / .in / .out), commands without a filter byte for byte, the exit
// code kept, the full output's log and its rotation, the stats Token Usage sums, the Claude Code hook's
// rewrite (builtins, pipelines, chains, redirections) and its permission decision; end to end through
// `odin-editor --condense` / `--condense-hook` when the editor was built (EDITOR_BIN).
//
// ODIN_CONDENSE_UPDATE=1 writes the .out files from what the filters give (review them before committing).
#include "condense/condense.hpp"
#include "condense/hook.hpp"
#include "condense/engines.hpp"
#include "condense/run.hpp"

#include "core/files.hpp"
#include "core/json.hpp"
#include "core/process.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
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

namespace fs = std::filesystem;
using namespace ed::condense;
using ed::Json;

bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

std::string read_file(const fs::path& p) {
	std::ifstream in(p, std::ios::binary);
	std::stringstream s;
	s << in.rdbuf();
	return s.str();
}

void write_file(const fs::path& p, const std::string& text) {
	std::ofstream out(p, std::ios::binary);
	out << text;
}

void set_env(const char* name, const std::string& value) {
#ifdef _WIN32
	_putenv_s(name, value.c_str());
#else
	setenv(name, value.c_str(), 1);
#endif
}

std::vector<std::string> words(const std::string& line) {
	std::vector<std::string> out;
	std::istringstream in(line);
	for (std::string w; in >> w;) out.push_back(w);
	return out;
}

// ---- the golden files ----

void test_golden() {
	const fs::path dir = CONDENSE_FIXTURES;
	const bool update = std::getenv("ODIN_CONDENSE_UPDATE") != nullptr;
	std::vector<fs::path> cmds;
	for (const auto& e : fs::directory_iterator(dir))
		if (e.path().extension() == ".cmd") cmds.push_back(e.path());
	std::sort(cmds.begin(), cmds.end());
	CHECK(cmds.size() >= 30);
	for (const fs::path& cmd : cmds) {
		std::istringstream spec(read_file(cmd));
		std::string line;
		std::getline(spec, line);
		const std::vector<std::string> argv = words(line);
		int exit_code = 0;
		for (std::string l; std::getline(spec, l);)
			if (l.starts_with("exit=")) exit_code = std::atoi(l.c_str() + 5);
		fs::path in = cmd, out = cmd;
		in.replace_extension(".in");
		out.replace_extension(".out");
		const std::string input = read_file(in);
		Stats stats;
		const std::string text = condense(argv, input, exit_code, stats);
		if (update) {
			write_file(out, text);
			continue;
		}
		const std::string expected = read_file(out);
		if (text != expected) {
			++g_failures;
			std::printf("FAILED golden %s: got\n----\n%s----\n", cmd.stem().string().c_str(), text.c_str());
		}
		++g_checks;
		// the stats agree with the text
		CHECK(stats.bytes_in == input.size());
		CHECK(stats.bytes_out == text.size());
		CHECK(stats.lines_out == count_lines(text));
		if (cmd.stem() != "unknown" && cmd.stem() != "git_status_short") {
			CHECK(!stats.filter.empty());
			CHECK(text.size() < input.size());
			CHECK(stats.tokens_saved > 0);
		}
		// what may never be dropped
		for (const char* keep : { "error", "FAILED", "FAIL:", "panicked", "Error 1", "warning:", "Permission denied" }) {
			if (!has(input, keep)) continue;
			if (!has(text, keep)) {
				++g_failures;
				std::printf("FAILED golden %s: dropped a \"%s\" line\n", cmd.stem().string().c_str(), keep);
			}
		}
	}
}

// what a filter is sure to keep, whatever the golden files say
void test_keeps() {
	Stats s;
	const std::string cargo = condense({ "cargo", "build" }, "   Compiling a v1\nerror[E0425]: cannot find value `x`\n --> src/main.rs:3:5\n", 101, s);
	CHECK(has(cargo, "error[E0425]") && has(cargo, "src/main.rs:3:5") && !has(cargo, "Compiling"));
	// an unknown line of a known tool stays
	const std::string git = condense({ "git", "status" }, "fatal: not a git repository (or any of the parent directories): .git\n", 128, s);
	CHECK(git == "fatal: not a git repository (or any of the parent directories): .git\n");
	// a failure never comes back empty
	const std::string empty = condense({ "cargo", "build" }, "   Compiling a v1\n", 1, s);
	CHECK(!empty.empty());
	// ANSI codes and redrawn lines
	CHECK(clean("\x1b[1;31mred\x1b[0m\n") == "red\n");
	CHECK(clean("a\r\nb\n") == "a\nb\n");
	CHECK(clean("10%\r50%\r100%\n") == "100%\n");
	CHECK(clean("done\r\n") == "done\n");
	CHECK(clean("50%\r\x1b[K\n") == "\n"); // redrawn, then erased: nothing left on the line
	CHECK(clean("done\r\n") == "done\n");
	CHECK(clean("\x1b]0;title\x07x\n") == "x\n");
}

// ---- no filter: byte for byte ----

void test_unknown_identity() {
	std::string bytes;
	for (int i = 0; i < 512; ++i) bytes += static_cast<char>(i * 37 % 256);
	bytes += "\x1b[31m\r\n\r\n\n\nsame\nsame\n";
	for (const std::vector<std::string>& argv : std::vector<std::vector<std::string>>{
			 { "mytool" }, { "git", "push" }, { "cargo", "run" }, { "npm", "run", "dev" }, { "docker", "logs", "-f", "web" }, { "echo", "x" }, {} }) {
		Stats s;
		CHECK(condense(argv, bytes, 0, s) == bytes);
		CHECK(s.filter.empty() && s.tokens_saved == 0 && !s.dropped());
	}
}

void test_filter_of() {
	CHECK(filter_of({ "git", "status" }) == "git-status");
	CHECK(filter_of({ "/usr/bin/git", "-C", "repo", "--no-pager", "diff", "--cached" }) == "git-diff");
	CHECK(filter_of({ "git", "-c", "color.ui=never", "log", "-5" }) == "git-log");
	CHECK(filter_of({ "git.exe", "show", "HEAD" }) == "git-show");
	CHECK(filter_of({ "git", "commit", "-m", "x" }).empty());
	CHECK(filter_of({ "cargo", "+nightly", "test" }) == "cargo");
	CHECK(filter_of({ "cargo", "run" }).empty());
	CHECK(filter_of({ "go", "test", "./..." }) == "go");
	CHECK(filter_of({ "go", "run", "." }).empty());
	CHECK(filter_of({ "npm", "ci" }) == "js-install");
	CHECK(filter_of({ "npm", "run", "build" }) == "js-script");
	CHECK(filter_of({ "npm", "run", "dev" }).empty());
	CHECK(filter_of({ "npm", "run", "test:watch" }).empty());
	CHECK(filter_of({ "pnpm", "lint" }) == "js-script");
	CHECK(filter_of({ "yarn" }) == "js-install");
	CHECK(filter_of({ "npm.cmd", "test" }) == "js-script");
	CHECK(filter_of({ "npx", "jest", "src" }) == "js-test");
	CHECK(filter_of({ "npx", "vitest", "run" }) == "js-test");
	CHECK(filter_of({ "jest", "--watch" }).empty());
	CHECK(filter_of({ "pnpm", "exec", "vitest", "run" }) == "js-test");
	CHECK(filter_of({ "python3", "-m", "pytest", "-q" }) == "pytest");
	CHECK(filter_of({ "python3", "-m", "http.server" }).empty());
	CHECK(filter_of({ "uv", "run", "pytest" }) == "pytest");
	CHECK(filter_of({ "make", "-j8" }) == "build");
	CHECK(filter_of({ "cmake", "--build", "build" }) == "build");
	CHECK(filter_of({ "cmake", "-E", "copy", "a", "b" }).empty());
	CHECK(filter_of({ "ninja" }) == "build");
	CHECK(filter_of({ "ctest", "-LE", "gpu" }) == "ctest");
	CHECK(filter_of({ "ls", "-la" }) == "ls");
	CHECK(filter_of({ "find", ".", "-name", "*.o", "-delete" }).empty());
	CHECK(filter_of({ "tree" }) == "tree");
	CHECK(filter_of({ "rg", "-n", "x" }) == "grep");
	CHECK(filter_of({ "rg", "--json", "x" }).empty());
	CHECK(filter_of({ "docker", "compose", "up" }).empty()); // attached: never ends
	CHECK(filter_of({ "docker", "compose", "up", "-d" }) == "docker");
	CHECK(filter_of({ "docker-compose", "pull" }) == "docker");
	CHECK(filter_of({ "docker", "buildx", "build", "." }) == "docker");
	CHECK(filter_of({ "docker", "logs", "web" }) == "docker-logs");
	CHECK(filter_of({ "docker", "logs", "--follow", "web" }).empty());
	CHECK(filter_of({ "docker", "run", "-it", "x" }).empty());
	CHECK(filter_of({ "kubectl", "get", "pods" }) == "kubectl");
	CHECK(filter_of({ "kubectl", "get", "pods", "-w" }).empty());
	CHECK(filter_of({ "kubectl", "logs", "web" }) == "kubectl-logs");
	CHECK(filter_of({ "kubectl", "exec", "-it", "web", "--", "sh" }).empty());
	CHECK(program_name("C:\\Program Files\\Git\\cmd\\GIT.EXE") == "git");
}

// ---- the hook: rewriting ----

void test_split() {
	std::vector<Part> parts;
	CHECK(split_command("git status", parts) && parts.size() == 1 && parts[0].argv == std::vector<std::string>({ "git", "status" }));
	CHECK(split_command("cd 'my dir' && FOO=1 cargo test -- --nocapture 2>&1; ls", parts) && parts.size() == 3);
	CHECK(parts[0].argv == std::vector<std::string>({ "cd", "my dir" }));
	CHECK(parts[1].argv == std::vector<std::string>({ "cargo", "test", "--", "--nocapture" })); // the assignment and 2>&1 left out
	CHECK(parts[1].text == "cargo test -- --nocapture 2>&1");
	CHECK(split_command("git log | head -5", parts) && parts.size() == 2 && !parts[0].last_of_pipeline && parts[1].last_of_pipeline);
	CHECK(split_command("grep -r \"a b\" src", parts) && parts[0].argv[2] == "a b");
	for (const char* no : { "git diff > out.patch", "cat <<EOF\nx\nEOF", "(cd x && make)", "sleep 5 &", "git status 2>/dev/null", "echo $(date)",
			 "echo `date`", "if true; then make; fi", "for f in *; do ls $f; done", "git status\nls", "echo 'unclosed", "make &&", "cmd |& tee x",
			 "make < input" })
		CHECK(!split_command(no, parts));
}

void test_rewrite() {
	const std::string exe = "/Applications/Odin.app/Contents/MacOS/odin-editor";
	const std::string p = "\"" + exe + "\" --condense -- ";
	CHECK(rewrite_command("git status", exe) == p + "git status");
	CHECK(rewrite_command("  cargo test --all", exe) == "  " + p + "cargo test --all");
	CHECK(rewrite_command("cd src && git diff && ls -la", exe) == "cd src && " + p + "git diff && " + p + "ls -la");
	CHECK(rewrite_command("RUST_LOG=debug cargo test", exe) == "RUST_LOG=debug " + p + "cargo test");
	CHECK(rewrite_command("cat log.txt | grep error", exe) == "cat log.txt | " + p + "grep error"); // the last of a pipeline only
	CHECK(rewrite_command("git diff | git apply", exe).empty());
	CHECK(rewrite_command("git log --oneline | head -20", exe).empty());
	CHECK(rewrite_command("make 2>&1", exe) == p + "make 2>&1");
	// builtins, wrappers, programs without a filter, a program from a variable
	for (const char* same : { "cd src", "export A=1", "source env.sh", ". ./env.sh", "echo hi", "sudo make install", "time cargo build", "env A=1 make",
			 "git push", "npm run dev", "python app.py", "$GIT status", "\"$(which git)\" status", "./build.sh", "git diff > x.patch" })
		CHECK(rewrite_command(same, exe).empty());
	// once only
	CHECK(rewrite_command(p + "git status", exe).empty());
	// Windows: forward slashes, quoted
	CHECK(rewrite_command("git status", "C:/Program Files/Odin/odin-editor.exe") == "\"C:/Program Files/Odin/odin-editor.exe\" --condense -- git status");
}

// ---- the hook: permissions ----

void test_rules() {
	CHECK(rule_matches("git status:*", "git status"));
	CHECK(rule_matches("git status:*", "git status --short"));
	CHECK(!rule_matches("git status:*", "git statusx"));
	CHECK(rule_matches("npm run test", "npm run test"));
	CHECK(!rule_matches("npm run test", "npm run test -- --all"));
	CHECK(rule_matches("cargo *", "cargo test"));
	CHECK(rule_matches("cargo *", "cargo"));
	CHECK(!rule_matches("cargo *", "cargox"));
	CHECK(rule_matches("", "anything"));
	CHECK(rule_matches("*", "anything"));
	const Rules r = parse_rules({ R"J({"permissions":{"allow":["Bash(cargo test:*)","Read(*)","Bash"],"deny":["Bash(git push:*)"],"ask":["Bash(make *)"]}})J",
		"not json", R"J({"permissions":{"allow":["Bash(npm run build)"]}})J" });
	CHECK(r.allow.size() == 3 && r.allow[0] == "cargo test:*" && r.allow[1].empty() && r.allow[2] == "npm run build");
	CHECK(r.deny.size() == 1 && r.deny[0] == "git push:*");
	CHECK(r.ask.size() == 1 && r.ask[0] == "make *");
	std::vector<Part> parts;
	split_command("git -c core.pager=x status", parts);
	CHECK(!read_only(parts[0]));
	split_command("git -C repo diff --cached", parts);
	CHECK(read_only(parts[0]));
	split_command("rg --pre ./x foo", parts);
	CHECK(!read_only(parts[0]));
	split_command("cargo test", parts);
	CHECK(!read_only(parts[0]));
}

std::string payload(const std::string& command, const std::string& mode, bool background = false) {
	return Json::object({ { "session_id", "s1" }, { "hook_event_name", "PreToolUse" }, { "tool_name", "Bash" }, { "permission_mode", mode },
						 { "cwd", "/work" },
						 { "tool_input", Json::object({ { "command", command }, { "description", "Run it" }, { "timeout", 120000 }, { "run_in_background", background } }) } })
		.dump();
}

void test_hook_output() {
	const std::string exe = "/opt/odin/odin-editor";
	const Rules none;
	// read-only: approved and rewritten in the default mode, the other fields kept
	std::string out = hook_output(payload("git status", "default"), exe, true, none);
	auto j = Json::parse(out);
	CHECK(j.has_value());
	if (j) {
		const Json& h = (*j)["hookSpecificOutput"];
		CHECK(h["hookEventName"].as_string() == "PreToolUse");
		CHECK(h["permissionDecision"].as_string() == "allow");
		CHECK(h["updatedInput"]["command"].as_string() == "\"/opt/odin/odin-editor\" --condense -- git status");
		CHECK(h["updatedInput"]["description"].as_string() == "Run it");
		CHECK(h["updatedInput"]["timeout"].as_int() == 120000);
	}
	// a command that would ask: left as it is, so Claude Code asks about what the model wrote
	CHECK(hook_output(payload("cargo test", "default"), exe, true, none).empty());
	CHECK(hook_output(payload("cargo test", "acceptEdits"), exe, true, none).empty());
	// allowed by the user's rule: rewritten
	Rules allow;
	allow.allow = { "cargo test:*" };
	CHECK(has(hook_output(payload("cargo test --lib", "default"), exe, true, allow), "--condense -- cargo test --lib"));
	// every part of a chain must be allowed
	CHECK(hook_output(payload("cargo test && rm -rf target", "default"), exe, true, allow).empty());
	CHECK(has(hook_output(payload("cd x && cargo test", "default"), exe, true, allow), "cd x && \\\"/opt/odin/odin-editor\\\" --condense -- cargo test"));
	// bypass: rewritten, unless a deny or ask rule names it
	CHECK(has(hook_output(payload("cargo test", "bypassPermissions"), exe, true, none), "--condense -- cargo test"));
	Rules deny;
	deny.deny = { "cargo test:*" };
	CHECK(hook_output(payload("cargo test", "bypassPermissions"), exe, true, deny).empty());
	Rules ask;
	ask.ask = { "git status" };
	CHECK(hook_output(payload("git status", "bypassPermissions"), exe, true, ask).empty());
	// off, plan mode, background commands, other tools, nothing to condense
	CHECK(hook_output(payload("git status", "default"), exe, false, none).empty());
	CHECK(hook_output(payload("git status", "plan"), exe, true, none).empty());
	CHECK(hook_output(payload("cargo build", "bypassPermissions", true), exe, true, none).empty());
	CHECK(hook_output(R"({"tool_name":"Read","tool_input":{"file_path":"/x"}})", exe, true, none).empty());
	CHECK(hook_output(payload("git push", "bypassPermissions"), exe, true, none).empty());
	CHECK(hook_output("not json", exe, true, none).empty());
}

// ---- running: exit codes, the log, the stats ----

void test_run_command() {
#ifdef _WIN32
	const std::vector<std::string> failing = { "cmd", "/c", "echo out& echo err 1>&2& exit /b 3" };
#else
	const std::vector<std::string> failing = { "sh", "-c", "echo out; echo err >&2; exit 3" };
#endif
	RunResult r = run_command(failing, false);
	CHECK(r.started);
	CHECK(r.exit_code == 3);
	CHECK(has(r.output, "out") && has(r.output, "err"));
#ifndef _WIN32
	// stdin closed at once: a program that reads it ends
	r = run_command({ "cat" }, false);
	CHECK(r.started && r.exit_code == 0 && r.output.empty());
	r = run_command({ "sh", "-c", "exit 0" }, false);
	CHECK(r.exit_code == 0);
#endif
	r = run_command({ "odin-no-such-program-xyz" }, false);
	CHECK(!r.started);
}

void test_log_and_stats(const fs::path& tmp) {
	const fs::path dir = tmp / "logs";
	fs::path first;
	for (int i = 0; i < 5; ++i) {
		const fs::path p = save_log(dir, { "git", "status" }, "line " + std::to_string(i) + "\n", 3);
		CHECK(!p.empty() && fs::exists(p));
		if (i == 0) first = p;
		std::this_thread::sleep_for(std::chrono::milliseconds(3));
	}
	size_t n = 0;
	for (const auto& e : fs::directory_iterator(dir)) n += e.path().extension() == ".log";
	CHECK(n == 3);
	CHECK(!fs::exists(first)); // the oldest went
	const fs::path stats = tmp / "usage" / "condense.jsonl";
	Record a;
	a.t = 1000;
	a.command = "git status";
	a.stats.filter = "git-status";
	a.stats.bytes_in = 4000;
	a.stats.bytes_out = 400;
	a.stats.tokens_saved = 900;
	append_record(stats, a);
	Record b = a;
	b.t = 2000;
	b.stats.tokens_saved = 100;
	append_record(stats, b);
	const Saved all = read_saved(stats, 0, 3000);
	CHECK(all.tokens == 1000 && all.commands == 2 && all.bytes_in == 8000);
	const Saved late = read_saved(stats, 1500, 3000);
	CHECK(late.tokens == 100 && late.commands == 1);
	CHECK(read_saved(tmp / "none.jsonl", 0, 3000).commands == 0);
	const auto line = Json::parse(record_line(a));
	CHECK(line && (*line)["cmd"].as_string() == "git status" && (*line)["tokens_saved"].as_int() == 900);
}

// ---- end to end: the editor's own entries ----

void test_editor(const fs::path& tmp) {
#ifdef EDITOR_BIN
	const std::string exe = EDITOR_BIN;
	if (!fs::exists(exe)) {
		std::printf("skipped: %s not built\n", exe.c_str());
		return;
	}
#ifndef _WIN32
	// the exit code, whatever the output
	ed::ProcessResult r = ed::Process::run({ exe, "--condense", "--", "sh", "-c", "echo hi; exit 7" }, tmp);
	CHECK(r.exit_code == 7);
	CHECK(r.out == "hi\n");
	// no filter: byte for byte
	r = ed::Process::run({ exe, "--condense", "--", "printf", "a\\033[31mb\\r\\nc" }, tmp);
	CHECK(r.exit_code == 0 && r.out == "a\x1b[31mb\r\nc");
	// stdin goes to the command
	r = ed::Process::run({ exe, "--condense", "--", "cat" }, tmp, "from stdin\n");
	CHECK(r.exit_code == 0 && r.out == "from stdin\n");
	// command not found
	r = ed::Process::run({ exe, "--condense", "--", "odin-no-such-program-xyz" }, tmp);
	CHECK(r.exit_code == 127);
#endif
	// a real git status: condensed, the full output kept, the savings recorded
	const fs::path repo = tmp / "repo";
	fs::create_directories(repo);
	ed::Process::run({ "git", "init", "-q", "-b", "main" }, repo);
	// untracked files past the 100 a section shows: worth condensing (the note about the log costs tokens too)
	for (int i = 0; i < 160; ++i) write_file(repo / ("file" + std::to_string(i) + ".txt"), "x\n");
	ed::ProcessResult g = ed::Process::run({ exe, "--condense", "--", "git", "status" }, repo);
	CHECK(g.exit_code == 0);
	CHECK(has(g.out, "Untracked files:") && has(g.out, "  file0.txt") && !has(g.out, "(use \"git add") && has(g.out, "... 60 more"));
	CHECK(has(g.out, "[odin: output condensed"));
	const fs::path logs = ed::files::config_dir() / "condense";
	size_t n = 0;
	if (fs::exists(logs))
		for (const auto& e : fs::directory_iterator(logs)) n += e.path().extension() == ".log";
	CHECK(n >= 1);
	CHECK(read_saved(ed::files::config_dir() / "usage" / "condense.jsonl", 0, 1LL << 40).commands >= 1);
#ifndef _WIN32
	// a small output is not worth the note: as it came, nothing logged
	write_file(tmp / "small.txt", "x\n");
	ed::ProcessResult small = ed::Process::run({ exe, "--condense", "--", "ls", "-la", (tmp / "small.txt").string() }, tmp);
	CHECK(small.exit_code == 0 && !has(small.out, "[odin:") && has(small.out, "small.txt"));
#endif
	// the hook: rewritten in bypass mode; nothing once [ai] condense is off
	ed::ProcessResult h = ed::Process::run({ exe, "--condense-hook" }, tmp, payload("git status", "bypassPermissions"));
	CHECK(h.exit_code == 0 && has(h.out, "--condense -- git status") && has(h.out, "\"allow\""));
	// where that odin-editor reads it (Config::user_file): on Windows beside the exe when its folder is writable
	// (the portable layout), else the config folder
#ifdef _WIN32
	const fs::path user_toml = fs::path(exe).parent_path() / "editor.toml";
#else
	const fs::path user_toml = ed::files::config_dir() / "editor.toml";
#endif
	const bool had_toml = fs::exists(user_toml);
	std::string kept_toml;
	if (had_toml) ed::files::read(user_toml, kept_toml);
	write_file(user_toml, "[ai]\ncondense = false\n");
	h = ed::Process::run({ exe, "--condense-hook" }, tmp, payload("git status", "bypassPermissions"));
	CHECK(h.exit_code == 0 && h.out.empty());
	if (had_toml) write_file(user_toml, kept_toml);
	else fs::remove(user_toml);
#else
	(void)tmp;
#endif
}

} // namespace

// Codex's PreToolUse (a turn_id) and Gemini CLI's BeforeTool: only reading commands, the engine's own format
void test_other_engines() {
	const std::string exe = "/opt/odin/odin-editor";
	const Rules none;
	auto codex = [](const std::string& command, const std::string& mode) {
		return Json::object({ { "session_id", "c1" }, { "turn_id", "t1" }, { "hook_event_name", "PreToolUse" }, { "tool_name", "Bash" },
							 { "permission_mode", mode }, { "cwd", "/work" }, { "tool_input", Json::object({ { "command", command } }) } })
			.dump();
	};
	auto gemini = [](const std::string& command) {
		return Json::object({ { "session_id", "g1" }, { "hook_event_name", "BeforeTool" }, { "tool_name", "run_shell_command" }, { "cwd", "/work" },
							 { "tool_input", Json::object({ { "command", command }, { "description", "look" } }) } })
			.dump();
	};
	auto j = Json::parse(hook_output(codex("git status", "default"), exe, true, none));
	CHECK(j && (*j)["hookSpecificOutput"]["permissionDecision"].as_string() == "allow");
	CHECK(j && has((*j)["hookSpecificOutput"]["updatedInput"]["command"].as_string(), "--condense -- git status"));
	// Claude Code's allow rules say nothing about Codex: a command that writes goes on as written
	Rules allow;
	allow.allow = { "cargo test:*" };
	CHECK(hook_output(codex("cargo test", "default"), exe, true, allow).empty());
	CHECK(has(hook_output(codex("cargo test", "bypassPermissions"), exe, true, none), "--condense -- cargo test"));
	j = Json::parse(hook_output(gemini("git diff"), exe, true, none));
	CHECK(j.has_value());
	if (j) {
		const Json& h = (*j)["hookSpecificOutput"];
		CHECK(h["hookEventName"].as_string() == "BeforeTool");
		CHECK(!h.has("permissionDecision")); // Gemini CLI still asks as it would
		CHECK(has(h["tool_input"]["command"].as_string(), "--condense -- git diff"));
		CHECK(h["tool_input"]["description"].as_string() == "look");
	}
	CHECK(hook_output(gemini("cargo test"), exe, true, none).empty());
	CHECK(hook_output(R"({"hook_event_name":"BeforeTool","tool_name":"read_file","tool_input":{"command":"git status"}})", exe, true, none).empty());
}

// a session's switch (off-sessions) and the engines' files with Odin's hook in and out
void test_engine_files() {
	CHECK(listed_off("a\nh-123\n", "h-123"));
	CHECK(listed_off("h-123\r\n", "h-123#codex")); // a lane: its session's switch
	CHECK(!listed_off("h-1234\n", "h-123"));
	CHECK(!listed_off("", "h-123"));
	CHECK(!listed_off("\n", ""));
	const std::string cmd = "/opt/odin/odin-editor --condense-hook";
	// Codex: a new file; the same again changes nothing; the user's hooks kept; taken out again
	std::string c = codex_hooks("", cmd, true);
	auto j = Json::parse(c);
	CHECK(j && (*j)["hooks"]["PreToolUse"].size() == 1 && (*j)["hooks"]["PreToolUse"][0]["matcher"].as_string() == "^Bash$");
	CHECK(codex_hooks(c, cmd, true).empty());
	const std::string user = R"({"hooks":{"PreToolUse":[{"matcher":"Bash","hooks":[{"type":"command","command":"mine"}]}],"Stop":[]},"x":1})";
	c = codex_hooks(user, cmd, true);
	j = Json::parse(c);
	CHECK(j && (*j)["hooks"]["PreToolUse"].size() == 2 && (*j)["x"].as_int() == 1 && (*j)["hooks"].has("Stop"));
	CHECK(j && (*j)["hooks"]["PreToolUse"][0]["hooks"][0]["command"].as_string() == "mine");
	// another executable's path: replaced, not added
	j = Json::parse(codex_hooks(c, "/new/odin-editor --condense-hook", true));
	CHECK(j && (*j)["hooks"]["PreToolUse"].size() == 2 && (*j)["hooks"]["PreToolUse"][1]["hooks"][0]["command"].as_string() == "/new/odin-editor --condense-hook");
	j = Json::parse(codex_hooks(c, cmd, false));
	CHECK(j && (*j)["hooks"]["PreToolUse"].size() == 1);
	CHECK(codex_hooks(user, cmd, false).empty()); // nothing of Odin's there
	j = Json::parse(codex_hooks(codex_hooks("", cmd, true), cmd, false));
	CHECK(j && !j->has("hooks")); // emptied: no "hooks" left
	CHECK(codex_hooks("{ not json", cmd, true).empty());
	CHECK(codex_hooks(R"({"hooks":[]})", cmd, true).empty());
	// Gemini: its settings kept, BeforeTool on run_shell_command
	const std::string settings = R"({"security":{"auth":{"selectedType":"oauth-personal"}}})";
	std::string g = gemini_settings(settings, cmd, true);
	j = Json::parse(g);
	CHECK(j && (*j)["security"]["auth"]["selectedType"].as_string() == "oauth-personal");
	CHECK(j && (*j)["hooks"]["BeforeTool"][0]["matcher"].as_string() == "run_shell_command");
	CHECK(j && (*j)["hooks"]["BeforeTool"][0]["hooks"][0]["timeout"].as_int() == 10000);
	j = Json::parse(gemini_settings(g, cmd, false));
	CHECK(j && j->dump() == Json::parse(settings)->dump());
}

int main() {
	// a home of its own: the logs, the stats and the editor's settings never touch the user's
	const fs::path tmp = fs::temp_directory_path() / ("odin-condense-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
	fs::create_directories(tmp / "home");
	set_env("HOME", (tmp / "home").string());
	set_env("USERPROFILE", (tmp / "home").string());
	set_env("XDG_CONFIG_HOME", (tmp / "home" / ".config").string());
	set_env("APPDATA", (tmp / "home" / "AppData").string());
	set_env("CLAUDE_CONFIG_DIR", (tmp / "home" / ".claude").string());
	set_env("ODIN_NO_CRASH_UPLOAD", "1");
	set_env("GIT_CONFIG_NOSYSTEM", "1");
	set_env("GIT_AUTHOR_NAME", "Test");
	set_env("GIT_AUTHOR_EMAIL", "test@example.com");

	test_golden();
	test_keeps();
	test_unknown_identity();
	test_filter_of();
	test_split();
	test_rewrite();
	test_rules();
	test_hook_output();
	test_other_engines();
	test_engine_files();
	test_run_command();
	test_log_and_stats(tmp);
	test_editor(tmp);

	std::error_code ec;
	fs::remove_all(tmp, ec);
	std::printf("%d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
