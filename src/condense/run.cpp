#include "condense/run.hpp"
#include "condense/engines.hpp"

#include "core/brand.hpp"
#include "core/files.hpp"
#include "core/json.hpp"
#include "core/process.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <ctime>
#include <format>
#include <fstream>
#include <memory>
#include <mutex>
#include <thread>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <csignal>
#include <unistd.h>
#endif

namespace ed::condense {

namespace {

#ifndef _WIN32
std::atomic<long long> g_child{ 0 };
volatile std::sig_atomic_t g_signal = 0;
// Ctrl-C, a timeout's SIGTERM: passed on to the command (its output so far is then printed, condensed)
extern "C" void forward_signal(int sig) {
	g_signal = sig;
	if (const long long pid = g_child.load(); pid > 0) ::kill(static_cast<pid_t>(pid), sig);
}
#endif

std::string command_label(const std::vector<std::string>& argv) {
	std::string out;
	for (const std::string& a : argv) {
		if (!out.empty()) out += ' ';
		const bool quote = a.empty() || a.find_first_of(" \t\"'") != std::string::npos;
		out += quote ? Json::quote(a) : a;
	}
	return out;
}

// "git status", "cargo test", "npm run build": the program and the words that say what it did
std::string short_command(const std::vector<std::string>& argv) {
	if (argv.empty()) return {};
	std::string out = program_name(argv[0]);
	int words = 0;
	for (size_t i = 1; i < argv.size() && words < 2; ++i) {
		if (argv[i].starts_with("-")) continue;
		if (argv[i].find_first_of("/\\.=") != std::string::npos) break; // a path, a value: not a sub-command
		out += " " + argv[i];
		++words;
	}
	return out;
}

std::string timestamp_id() {
	const auto now = std::chrono::system_clock::now();
	const std::time_t t = std::chrono::system_clock::to_time_t(now);
	const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000;
	std::tm tm{};
#ifdef _WIN32
	localtime_s(&tm, &t);
	const long long pid = static_cast<long long>(GetCurrentProcessId());
#else
	localtime_r(&t, &tm);
	const long long pid = static_cast<long long>(getpid());
#endif
	char buf[32];
	std::strftime(buf, sizeof(buf), "%Y%m%d-%H%M%S", &tm);
	return std::format("{}-{:03}-{}", buf, ms, pid);
}

} // namespace

RunResult run_command(const std::vector<std::string>& argv, bool pass_stdin) {
	RunResult result;
	if (argv.empty()) return result;
	struct Shared {
		std::mutex mutex;
		std::condition_variable done_cv;
		bool done = false;
		int code = -1;
		std::string output;
	};
	auto shared = std::make_shared<Shared>();
	auto on_output = [shared](std::string_view chunk) {
		std::lock_guard lock(shared->mutex);
		shared->output.append(chunk);
	};
	auto on_exit = [shared](int code) {
		std::lock_guard lock(shared->mutex);
		shared->code = code;
		shared->done = true;
		shared->done_cv.notify_all();
	};
	std::error_code ec;
	const fs::path cwd = fs::current_path(ec);
#ifdef _WIN32
	// a job: what it starts ends with it, and with this process when it is killed
	std::shared_ptr<Process> process = Process::spawn_tree(argv, cwd, on_output, on_exit);
#else
	// the same process group as this one: a Ctrl-C to the group reaches it as before
	std::shared_ptr<Process> process = Process::spawn(argv, cwd, on_output, on_exit);
#endif
	if (!process) return result;
	result.started = true;
#ifndef _WIN32
	g_child = process->pid();
	for (int sig : { SIGINT, SIGTERM, SIGHUP }) std::signal(sig, forward_signal);
#endif
	if (pass_stdin) {
		// detached: a stdin that never ends (a terminal) must not keep this process; the thread holds
		// the process so it outlives whoever returns first
		std::thread([process] {
			char buffer[16384];
			for (;;) {
#ifdef _WIN32
				HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
				DWORD n = 0;
				if (in == nullptr || in == INVALID_HANDLE_VALUE || !ReadFile(in, buffer, sizeof(buffer), &n, nullptr) || n == 0) break;
#else
				const ssize_t n = ::read(0, buffer, sizeof(buffer));
				if (n < 0 && errno == EINTR) continue;
				if (n <= 0) break;
#endif
				if (!process->write(std::string_view(buffer, static_cast<size_t>(n)))) break;
			}
			process->close_input();
		}).detach();
	} else {
		process->close_input();
	}
	{
		std::unique_lock lock(shared->mutex);
		shared->done_cv.wait(lock, [&] { return shared->done; });
		result.exit_code = shared->code;
		result.output = std::move(shared->output);
	}
#ifndef _WIN32
	g_child = 0;
	for (int sig : { SIGINT, SIGTERM, SIGHUP }) std::signal(sig, SIG_DFL);
	if (result.exit_code < 0) result.exit_code = g_signal != 0 ? 128 + g_signal : 1; // ended by a signal
#endif
	return result;
}

fs::path log_dir() { return files::config_dir() / "condense"; }
fs::path stats_file() { return files::config_dir() / "usage" / "condense.jsonl"; }

fs::path save_log(const fs::path& dir, const std::vector<std::string>& argv, std::string_view output, size_t keep) {
	std::error_code ec;
	fs::create_directories(dir, ec);
	fs::path file = dir / (timestamp_id() + ".log");
	for (int n = 1; fs::exists(file, ec); ++n) file = dir / std::format("{}-{}.log", timestamp_id(), n);
	std::string text = "$ " + command_label(argv) + "\n";
	text += output;
	if (!files::write(file, text)) return {};
	// the ids sort by time: the oldest go first
	std::vector<fs::path> logs;
	for (const auto& entry : fs::directory_iterator(dir, ec))
		if (entry.path().extension() == ".log") logs.push_back(entry.path());
	if (logs.size() > keep) {
		std::sort(logs.begin(), logs.end());
		for (size_t i = 0; i + keep < logs.size(); ++i) fs::remove(logs[i], ec);
	}
	return file;
}

std::string record_line(const Record& r) {
	return Json::object({ { "t", static_cast<long long>(r.t) }, { "cmd", r.command }, { "filter", r.stats.filter }, { "cwd", r.cwd },
			   { "bytes_in", static_cast<unsigned long long>(r.stats.bytes_in) }, { "bytes_out", static_cast<unsigned long long>(r.stats.bytes_out) },
			   { "lines_in", static_cast<unsigned long long>(r.stats.lines_in) }, { "lines_out", static_cast<unsigned long long>(r.stats.lines_out) },
			   { "tokens_saved", static_cast<long long>(r.stats.tokens_saved) }, { "exit", r.exit_code } })
		.dump();
}

void append_record(const fs::path& file, const Record& r) {
	std::error_code ec;
	fs::create_directories(file.parent_path(), ec);
	if (fs::file_size(file, ec) > 4u * 1024u * 1024u && !ec) {
		std::string text;
		if (files::read(file, text)) {
			size_t half = text.size() / 2;
			half = text.find('\n', half);
			files::write(file, half == std::string::npos ? std::string() : text.substr(half + 1));
		}
	}
	files::append(file, record_line(r) + "\n");
}

Saved read_saved(const fs::path& file, int64_t since, int64_t until) {
	Saved s;
	std::ifstream in(file, std::ios::binary);
	std::string line;
	while (std::getline(in, line)) {
		const auto v = Json::parse(line);
		if (!v || !v->is_object()) continue;
		const int64_t t = static_cast<int64_t>((*v)["t"].as_number());
		if (t < since || t >= until) continue;
		s.tokens += static_cast<int64_t>((*v)["tokens_saved"].as_number());
		s.bytes_in += static_cast<int64_t>((*v)["bytes_in"].as_number());
		s.bytes_out += static_cast<int64_t>((*v)["bytes_out"].as_number());
		++s.commands;
	}
	return s;
}

int run_main(const std::vector<std::string>& args) {
	std::vector<std::string> argv = args;
	if (!argv.empty() && argv.front() == "--") argv.erase(argv.begin());
	if (argv.empty()) {
		std::fprintf(stderr, "usage: %s --condense -- <command> [arguments...]\n", brand::kExe);
		return 2;
	}
#ifdef _WIN32
	_setmode(_fileno(stdout), _O_BINARY); // the bytes as they came (no \n -> \r\n)
#endif
	RunResult run = run_command(argv, true);
	if (!run.started) {
		std::fprintf(stderr, "%s: %s: command not found\n", brand::kExe, argv[0].c_str());
		return 127;
	}
	// ODIN_CONDENSE=0, or a session that turned condensing off since: this command as it is
	Stats stats;
	std::string text = off_here() ? run.output : condense(argv, run.output, run.exit_code, stats);
	if (stats.filter.empty() || !stats.dropped()) {
		std::fwrite(text.data(), 1, text.size(), stdout);
		std::fflush(stdout);
		return run.exit_code;
	}
	// the line that says where the full output is; a condensed text that saves less than it costs is not worth it
	fs::path log = log_dir() / "00000000-000000-000-0.log"; // its length, before it is written
	auto note_for = [&](const fs::path& p) {
		return std::format("[odin: output condensed, {} of {} lines shown; full output: {}]\n", stats.lines_out, stats.lines_in, files::generic(p));
	};
	if (estimate_tokens(text) + estimate_tokens(note_for(log)) + 8 >= estimate_tokens(run.output)) {
		std::fwrite(run.output.data(), 1, run.output.size(), stdout);
		std::fflush(stdout);
		return run.exit_code;
	}
	log = save_log(log_dir(), argv, run.output);
	if (!log.empty()) {
		if (!text.empty() && text.back() != '\n') text += '\n';
		const std::string note = note_for(log);
		text += note;
		stats.tokens_saved = std::max<int64_t>(0, stats.tokens_saved - estimate_tokens(note));
	}
	std::fwrite(text.data(), 1, text.size(), stdout);
	Record r;
	r.t = static_cast<int64_t>(std::time(nullptr));
	r.command = short_command(argv);
	std::error_code ec;
	r.cwd = files::generic(fs::current_path(ec));
	r.stats = stats;
	r.exit_code = run.exit_code;
	append_record(stats_file(), r);
	std::fflush(stdout);
	return run.exit_code;
}

} // namespace ed::condense
