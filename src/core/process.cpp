#include "core/process.hpp"

#include <cctype>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <cwchar>
#include <mutex>
#include <chrono>
#include <cstdio>
#include <thread>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#include <cstring>
#include <string>
#if defined(__APPLE__)
#include <libproc.h>
#include <sys/proc_info.h>
#endif
extern char** environ;
#endif

namespace ed {

namespace {
std::mutex& routing_mutex() {
	static auto* m = new std::mutex;
	return *m;
}
RemoteProcessRouting& routing() {
	static auto* r = new RemoteProcessRouting;
	return *r;
}
ProcessResult remote_run(const std::vector<std::string>& argv, const fs::path& cwd, std::string_view input) {
	decltype(RemoteProcessRouting::run) fn;
	{
		std::lock_guard lock(routing_mutex());
		fn = routing().run;
	}
	return fn && !argv.empty() ? fn(argv, cwd, input) : ProcessResult{};
}
std::unique_ptr<Process> remote_spawn(const std::vector<std::string>& argv, const fs::path& cwd, std::function<void(std::string_view)> on_output,
	std::function<void(int)> on_exit, const std::vector<std::string>& extra_env, std::function<void(std::string_view)> on_stderr) {
	decltype(RemoteProcessRouting::spawn) fn;
	{
		std::lock_guard lock(routing_mutex());
		fn = routing().spawn;
	}
	if (!fn || argv.empty()) return nullptr;
	return fn(argv, cwd, std::move(on_output), std::move(on_exit), extra_env, std::move(on_stderr));
}
} // namespace

void Process::set_remote_routing(RemoteProcessRouting r) {
	std::lock_guard lock(routing_mutex());
	routing() = std::move(r);
}

bool is_remote_cwd(const fs::path& cwd) {
	const std::string p = cwd.generic_string();
	if (p.size() < 5 || (p[4] != '/' && p[4] != '\\')) return false;
	std::string scheme = p.substr(0, 4);
	for (char& c : scheme) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	return scheme == "ssh:" || scheme == "wsl:" || scheme == "ctr:";
}

#ifdef _WIN32

namespace {

std::wstring widen(std::string_view s) {
	if (s.empty()) return {};
	const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
	std::wstring w(static_cast<size_t>(n), L'\0');
	MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
	return w;
}

// one argument, quoted the way CommandLineToArgvW reads it
void append_quoted(std::wstring& line, const std::wstring& arg) {
	if (!line.empty()) line += L' ';
	if (!arg.empty() && arg.find_first_of(L" \t\"") == std::wstring::npos) {
		line += arg;
		return;
	}
	line += L'"';
	size_t backslashes = 0;
	for (wchar_t c : arg) {
		if (c == L'\\') {
			backslashes++;
			continue;
		}
		if (c == L'"') line.append(backslashes * 2 + 1, L'\\');
		else line.append(backslashes, L'\\');
		backslashes = 0;
		line += c;
	}
	line.append(backslashes * 2, L'\\');
	line += L'"';
}

std::wstring command_line(const std::vector<std::string>& argv) {
	std::wstring line;
	for (const auto& a : argv) append_quoted(line, widen(a));
	return line;
}

std::wstring environment_block(const std::vector<std::string>& extra) {
	// an extra one replaces the editor's of the same name (names are case-insensitive: "PATH" is
	// "Path"); appended twice, the first one would win and the override be lost
	auto name_of = [](std::wstring_view entry) {
		// "=C:=C:\\dir" (a drive's current directory) keeps its leading '='
		const size_t eq = entry.find(L'=', entry.empty() || entry.front() != L'=' ? 0 : 1);
		std::wstring name(entry.substr(0, eq == std::wstring_view::npos ? entry.size() : eq));
		for (wchar_t& c : name) c = static_cast<wchar_t>(towupper(c));
		return name;
	};
	std::vector<std::wstring> wide;
	std::vector<std::wstring> replaced;
	for (const auto& e : extra) {
		wide.push_back(widen(e));
		replaced.push_back(name_of(wide.back()));
	}
	std::wstring block;
	if (wchar_t* env = GetEnvironmentStringsW()) {
		for (const wchar_t* p = env; *p; p += wcslen(p) + 1) {
			const std::wstring name = name_of(p);
			if (std::find(replaced.begin(), replaced.end(), name) != replaced.end()) continue;
			block.append(p).push_back(L'\0');
		}
		FreeEnvironmentStringsW(env);
	}
	for (const auto& e : wide) block.append(e).push_back(L'\0');
	block.push_back(L'\0');
	return block;
}

std::wstring env_var(const wchar_t* name) {
	const DWORD n = GetEnvironmentVariableW(name, nullptr, 0);
	if (n == 0) return {};
	std::wstring value(n, L'\0');
	value.resize(GetEnvironmentVariableW(name, value.data(), n));
	return value;
}

std::vector<std::wstring> split(const std::wstring& list, wchar_t separator) {
	std::vector<std::wstring> parts;
	size_t start = 0;
	while (start <= list.size()) {
		size_t end = list.find(separator, start);
		if (end == std::wstring::npos) end = list.size();
		if (end > start) parts.push_back(list.substr(start, end - start));
		start = end + 1;
	}
	return parts;
}

bool is_file(const std::wstring& path) {
	const DWORD attributes = GetFileAttributesW(path.c_str());
	return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring lower(std::wstring s) {
	for (wchar_t& c : s) c = static_cast<wchar_t>(towlower(c));
	return s;
}

// argv[0] as a file: PATH x PATHEXT, the way cmd.exe finds a command
std::wstring find_program(const std::wstring& name) {
	if (name.find_first_of(L"\\/:") != std::wstring::npos) return name; // a path already
	std::wstring pathext = env_var(L"PATHEXT");
	if (pathext.empty()) pathext = L".COM;.EXE;.BAT;.CMD";
	const std::vector<std::wstring> exts = split(pathext, L';');
	const bool has_ext = name.find(L'.') != std::wstring::npos;
	for (std::wstring dir : split(env_var(L"PATH"), L';')) {
		if (dir.size() > 1 && dir.front() == L'"' && dir.back() == L'"') dir = dir.substr(1, dir.size() - 2);
		if (!dir.empty() && dir.back() != L'\\' && dir.back() != L'/') dir += L'\\';
		if (has_ext && is_file(dir + name)) return dir + name;
		for (const std::wstring& ext : exts) {
			if (is_file(dir + name + ext)) return dir + name + ext;
		}
	}
	return {};
}

std::string narrow(const std::wstring& w) {
	if (w.empty()) return {};
	const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
	std::string s(static_cast<size_t>(n), '\0');
	WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
	return s;
}

struct Pipes {
	HANDLE in_read = nullptr, in_write = nullptr, out_read = nullptr, out_write = nullptr, err_read = nullptr, err_write = nullptr;
};

bool make_pipe(HANDLE& read, HANDLE& write, bool parent_reads) {
	SECURITY_ATTRIBUTES sa{ sizeof(sa), nullptr, TRUE };
	if (!CreatePipe(&read, &write, &sa, 0)) return false;
	SetHandleInformation(parent_reads ? read : write, HANDLE_FLAG_INHERIT, 0);
	return true;
}

bool start(const std::vector<std::string>& argv, const fs::path& cwd, Pipes& pipes, PROCESS_INFORMATION& info,
	const std::vector<std::string>& extra_env, bool separate_err, DWORD extra_flags = 0) {
	if (!make_pipe(pipes.in_read, pipes.in_write, false) || !make_pipe(pipes.out_read, pipes.out_write, true)) return false;
	if (separate_err && !make_pipe(pipes.err_read, pipes.err_write, true)) return false;
	STARTUPINFOW si{};
	si.cb = sizeof(si);
	// no window ever: CREATE_NO_WINDOW gives a console program a hidden console, and
	// SW_HIDE covers programs that open a window of their own (cmd /c, PowerShell)
	si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
	si.wShowWindow = SW_HIDE;
	si.hStdInput = pipes.in_read;
	si.hStdOutput = pipes.out_write;
	si.hStdError = separate_err ? pipes.err_write : pipes.out_write;
	std::wstring line = Process::windows_command_line(argv);
	std::wstring env = environment_block(extra_env);
	const std::wstring dir = cwd.empty() ? std::wstring() : cwd.wstring();
	const BOOL ok = CreateProcessW(nullptr, line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | extra_flags,
		env.data(), dir.empty() ? nullptr : dir.c_str(), &si, &info);
	CloseHandle(pipes.in_read);
	CloseHandle(pipes.out_write);
	if (pipes.err_write) CloseHandle(pipes.err_write);
	return ok != 0;
}

void drain(HANDLE handle, std::string& out) {
	char buffer[16384];
	DWORD read = 0;
	while (ReadFile(handle, buffer, sizeof(buffer), &read, nullptr) && read > 0) out.append(buffer, read);
}

} // namespace

ProcessResult Process::run(const std::vector<std::string>& argv, const fs::path& cwd, std::string_view input) {
	if (is_remote_cwd(cwd)) return remote_run(argv, cwd, input);
	ProcessResult result;
	Pipes pipes;
	PROCESS_INFORMATION info{};
	if (argv.empty() || !start(argv, cwd, pipes, info, {}, true)) return result;
	result.started = true;
	std::thread writer([&] {
		DWORD written = 0;
		if (!input.empty()) WriteFile(pipes.in_write, input.data(), static_cast<DWORD>(input.size()), &written, nullptr);
		CloseHandle(pipes.in_write);
	});
	std::thread errors([&] { drain(pipes.err_read, result.err); });
	drain(pipes.out_read, result.out);
	writer.join();
	errors.join();
	WaitForSingleObject(info.hProcess, INFINITE);
	DWORD code = 0;
	GetExitCodeProcess(info.hProcess, &code);
	result.exit_code = static_cast<int>(code);
	CloseHandle(pipes.out_read);
	CloseHandle(pipes.err_read);
	CloseHandle(info.hThread);
	CloseHandle(info.hProcess);
	return result;
}

namespace {

// The last owner can let the process go from its own exit callback (on its reader thread): that
// thread cannot be joined from itself, and has nothing left to do after the callback, so it is let go.
void finish(std::thread& t) {
	if (!t.joinable()) return;
	if (t.get_id() == std::this_thread::get_id()) t.detach();
	else t.join();
}

class Win32Process final : public Process {
public:
	~Win32Process() override {
		terminate();
		finish(reader_);
		finish(waiter_);
		if (reader_thread_) CloseHandle(reader_thread_);
		if (pipes_.in_write) CloseHandle(pipes_.in_write);
		// what it left behind (outside its job) may hold stderr: the read is cancelled, not waited for
		abandon_err_ = true;
		for (int i = 0; i < 40 && err_reader_.joinable() && !err_done_; ++i) {
			if (pipes_.err_read) CancelIoEx(pipes_.err_read, nullptr);
			if (err_thread_ready_ && err_thread_) CancelSynchronousIo(err_thread_);
			Sleep(25);
		}
		finish(err_reader_);
		if (err_thread_) CloseHandle(err_thread_);
		if (pipes_.out_read) CloseHandle(pipes_.out_read);
		if (pipes_.err_read) CloseHandle(pipes_.err_read);
		if (info_.hProcess) CloseHandle(info_.hProcess);
		if (info_.hThread) CloseHandle(info_.hThread);
		if (job_) CloseHandle(job_); // KILL_ON_JOB_CLOSE: what is left of the tree ends
	}
	bool launch(const std::vector<std::string>& argv, const fs::path& cwd, const std::vector<std::string>& env,
		std::function<void(std::string_view)> on_output, std::function<void(int)> on_exit,
		std::function<void(std::string_view)> on_stderr, bool tree = false) {
		const bool separate = static_cast<bool>(on_stderr);
		if (tree) {
			// the tree in a job: started suspended, put in the job, then let go (its children join it)
			job_ = CreateJobObjectW(nullptr, nullptr);
			if (job_) {
				JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
				limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
				SetInformationJobObject(job_, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
			}
		}
		if (!start(argv, cwd, pipes_, info_, env, separate, job_ ? CREATE_SUSPENDED : 0)) return false;
		if (job_) {
			AssignProcessToJobObject(job_, info_.hProcess);
			ResumeThread(info_.hThread);
		}
		running_ = true;
		if (separate) {
			err_reader_ = std::thread([this, on_stderr = std::move(on_stderr)] {
				HANDLE me = nullptr;
				DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &me, 0, FALSE, DUPLICATE_SAME_ACCESS);
				err_thread_ = me;
				err_thread_ready_ = true;
				char buffer[8192];
				DWORD read = 0;
				while (!abandon_err_ && ReadFile(pipes_.err_read, buffer, sizeof(buffer), &read, nullptr) && read > 0) on_stderr(std::string_view(buffer, read));
				err_done_ = true;
			});
		}
		// The exit is reported once its stdout ends. A program it started may hold that pipe after it ended
		// (handles are inherited on Windows: node behind claude.cmd gives ours to the MCP servers and
		// shells it starts): then the end of the process itself ends the reading, two seconds after it.
		reader_ = std::thread([this, on_output = std::move(on_output), on_exit = std::move(on_exit)] {
			HANDLE me = nullptr;
			DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &me, 0, FALSE, DUPLICATE_SAME_ACCESS);
			reader_thread_ = me;
			reader_thread_ready_ = true;
			char buffer[16384];
			DWORD read = 0;
			while (!abandon_ && ReadFile(pipes_.out_read, buffer, sizeof(buffer), &read, nullptr) && read > 0) on_output(std::string_view(buffer, read));
			reader_done_ = true;
			WaitForSingleObject(info_.hProcess, INFINITE);
			DWORD code = 0;
			GetExitCodeProcess(info_.hProcess, &code);
			running_ = false;
			if (on_exit) on_exit(static_cast<int>(code));
		});
		waiter_ = std::thread([this] {
			WaitForSingleObject(info_.hProcess, INFINITE);
			for (int i = 0; i < 40 && !reader_done_; ++i) Sleep(50);
			if (reader_done_) return;
			// what it left running holds the pipe: the rest of its tree ends (a job), the read is cancelled
			abandon_ = true;
			if (job_) TerminateJobObject(job_, 1);
			for (int i = 0; i < 20 && !reader_done_; ++i) {
				CancelIoEx(pipes_.out_read, nullptr);
				if (reader_thread_ready_ && reader_thread_) CancelSynchronousIo(reader_thread_);
				Sleep(50);
			}
		});
		return true;
	}
	long long pid() const override { return static_cast<long long>(info_.dwProcessId); }
	void kill() override { terminate(); }
	bool write(std::string_view data) override {
		std::lock_guard lock(write_mutex_);
		DWORD written = 0;
		return running_ && pipes_.in_write && WriteFile(pipes_.in_write, data.data(), static_cast<DWORD>(data.size()), &written, nullptr) &&
			written == data.size();
	}
	void close_input() override {
		std::lock_guard lock(write_mutex_);
		if (pipes_.in_write) CloseHandle(pipes_.in_write);
		pipes_.in_write = nullptr;
	}
	void terminate() override {
		if (!running_) return;
		if (job_) TerminateJobObject(job_, 1);
		else if (info_.hProcess) TerminateProcess(info_.hProcess, 1);
	}
	bool running() const override { return running_; }

private:
	HANDLE job_ = nullptr;
	Pipes pipes_;
	PROCESS_INFORMATION info_{};
	std::thread reader_, err_reader_, waiter_;
	HANDLE reader_thread_ = nullptr;
	HANDLE err_thread_ = nullptr;
	std::atomic<bool> err_thread_ready_{ false }, err_done_{ false }, abandon_err_{ false };
	std::atomic<bool> reader_thread_ready_{ false }, reader_done_{ false }, abandon_{ false };
	std::atomic<bool> running_{ false };
	std::mutex write_mutex_;
};

} // namespace

std::unique_ptr<Process> Process::spawn(const std::vector<std::string>& argv, const fs::path& cwd,
	std::function<void(std::string_view)> on_output, std::function<void(int)> on_exit, const std::vector<std::string>& extra_env,
	std::function<void(std::string_view)> on_stderr) {
	if (is_remote_cwd(cwd)) return remote_spawn(argv, cwd, std::move(on_output), std::move(on_exit), extra_env, std::move(on_stderr));
	auto process = std::make_unique<Win32Process>();
	if (argv.empty() || !process->launch(argv, cwd, extra_env, std::move(on_output), std::move(on_exit), std::move(on_stderr))) return nullptr;
	return process;
}

std::unique_ptr<Process> Process::spawn_tree(const std::vector<std::string>& argv, const fs::path& cwd,
	std::function<void(std::string_view)> on_output, std::function<void(int)> on_exit, const std::vector<std::string>& extra_env) {
	if (is_remote_cwd(cwd)) return remote_spawn(argv, cwd, std::move(on_output), std::move(on_exit), extra_env, {});
	auto process = std::make_unique<Win32Process>();
	if (argv.empty() || !process->launch(argv, cwd, extra_env, std::move(on_output), std::move(on_exit), {}, true)) return nullptr;
	return process;
}

std::unique_ptr<Process> Process::spawn_tree(const std::vector<std::string>& argv, const fs::path& cwd,
	std::function<void(std::string_view)> on_output, std::function<void(int)> on_exit, const std::vector<std::string>& extra_env,
	std::function<void(std::string_view)> on_stderr) {
	if (is_remote_cwd(cwd)) return remote_spawn(argv, cwd, std::move(on_output), std::move(on_exit), extra_env, std::move(on_stderr));
	auto process = std::make_unique<Win32Process>();
	if (argv.empty() || !process->launch(argv, cwd, extra_env, std::move(on_output), std::move(on_exit), std::move(on_stderr), true)) return nullptr;
	return process;
}

bool process_alive(long long pid) {
	if (pid <= 0) return false;
	HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
	if (!h) return false;
	DWORD code = 0;
	const bool alive = GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
	CloseHandle(h);
	return alive;
}

long long process_started(long long pid) {
	if (pid <= 0) return 0;
	HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
	if (!h) return 0;
	FILETIME created{}, ended{}, kernel{}, user{};
	long long at = 0;
	if (GetProcessTimes(h, &created, &ended, &kernel, &user)) {
		ULARGE_INTEGER t;
		t.LowPart = created.dwLowDateTime;
		t.HighPart = created.dwHighDateTime;
		at = static_cast<long long>(t.QuadPart / 10000000ULL) - 11644473600LL; // 1601 -> 1970
	}
	CloseHandle(h);
	return at > 0 ? at : 0;
}

bool kill_process_tree(long long pid) {
	if (!process_alive(pid)) return false;
	wchar_t command[64];
	swprintf(command, 64, L"taskkill /T /F /PID %lld", pid);
	STARTUPINFOW si{};
	si.cb = sizeof(si);
	PROCESS_INFORMATION pi{};
	if (CreateProcessW(nullptr, command, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
		WaitForSingleObject(pi.hProcess, 5000);
		CloseHandle(pi.hThread);
		CloseHandle(pi.hProcess);
	}
	if (process_alive(pid)) {
		if (HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, static_cast<DWORD>(pid))) {
			TerminateProcess(h, 1);
			CloseHandle(h);
		}
	}
	return true;
}

#else // POSIX

namespace {

// Pipes are close-on-exec from birth: two children spawned at the same time
// from two threads must not inherit each other's pipe ends (a `git diff`
// whose stdout write end leaked into a long-lived child never reaches EOF).
// The child gets its own ends through dup2, which clears the flag.
int make_pipe(int fds[2]) {
#if defined(__linux__)
	return pipe2(fds, O_CLOEXEC);
#else
	if (pipe(fds) != 0) return -1;
	fcntl(fds[0], F_SETFD, FD_CLOEXEC);
	fcntl(fds[1], F_SETFD, FD_CLOEXEC);
	return 0;
#endif
}

std::vector<char*> c_strings(const std::vector<std::string>& strings) {
	std::vector<char*> out;
	out.reserve(strings.size() + 1);
	for (const auto& s : strings) out.push_back(const_cast<char*>(s.c_str()));
	out.push_back(nullptr);
	return out;
}

std::vector<std::string> environment_with(const std::vector<std::string>& extra) {
	std::vector<std::string> env;
	for (char** e = environ; e && *e; ++e) env.emplace_back(*e);
	for (const auto& e : extra) env.push_back(e);
	return env;
}

// posix_spawn with the child's cwd set (posix_spawn_file_actions_addchdir_np where
// available; otherwise through /bin/sh "cd").
pid_t spawn_child(const std::vector<std::string>& argv, const fs::path& cwd, int in_fd, int out_fd, int err_fd,
	const std::vector<std::string>& extra_env, const int* close_fds, int close_count, bool group = false) {
	posix_spawn_file_actions_t actions;
	posix_spawn_file_actions_init(&actions);
	posix_spawn_file_actions_adddup2(&actions, in_fd, 0);
	posix_spawn_file_actions_adddup2(&actions, out_fd, 1);
	posix_spawn_file_actions_adddup2(&actions, err_fd, 2);
	for (int i = 0; i < close_count; ++i) posix_spawn_file_actions_addclose(&actions, close_fds[i]);
	std::vector<std::string> args = argv;
#if defined(__APPLE__)
	// the macOS 26 SDK deprecates the _np name for the POSIX 2024 one, which older
	// systems (the deployment target is 13.3) do not have: keep the _np one
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
	if (!cwd.empty()) posix_spawn_file_actions_addchdir_np(&actions, cwd.c_str());
#pragma clang diagnostic pop
#elif defined(__GLIBC__) && defined(__GLIBC_PREREQ) && __GLIBC_PREREQ(2, 29)
	if (!cwd.empty()) posix_spawn_file_actions_addchdir_np(&actions, cwd.c_str());
#else
	if (!cwd.empty()) {
		std::string script = "cd \"$0\" && exec \"$@\"";
		args.insert(args.begin(), { "/bin/sh", "-c", script, cwd.string() });
	}
#endif
	const std::vector<std::string> env = environment_with(extra_env);
	auto c_args = c_strings(args);
	auto c_env = c_strings(env);
	pid_t pid = -1;
	posix_spawnattr_t attributes;
	posix_spawnattr_init(&attributes);
#if defined(__APPLE__)
	// macOS: every descriptor not given by the file actions is closed in the
	// child (pipe() and fcntl() above are two steps another thread can fall between)
	posix_spawnattr_setflags(&attributes, static_cast<short>(POSIX_SPAWN_CLOEXEC_DEFAULT | (group ? POSIX_SPAWN_SETPGROUP : 0)));
#else
	if (group) posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETPGROUP);
#endif
	if (group) posix_spawnattr_setpgroup(&attributes, 0); // a group of its own: terminate() reaches its children
	const int error = posix_spawnp(&pid, c_args[0], &actions, &attributes, c_args.data(), c_env.data());
	posix_spawnattr_destroy(&attributes);
	posix_spawn_file_actions_destroy(&actions);
	return error == 0 ? pid : -1;
}

int wait_exit(pid_t pid) {
	int status = 0;
	while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
	if (WIFEXITED(status)) return WEXITSTATUS(status);
	return -1;
}

} // namespace

ProcessResult Process::run(const std::vector<std::string>& argv, const fs::path& cwd, std::string_view input) {
	if (is_remote_cwd(cwd)) return remote_run(argv, cwd, input);
	ProcessResult result;
	int in[2], out[2], err[2];
	if (argv.empty() || make_pipe(in) || make_pipe(out) || make_pipe(err)) return result;
	const int close_fds[] = { in[1], out[0], err[0] };
	const pid_t pid = spawn_child(argv, cwd, in[0], out[1], err[1], {}, close_fds, 3);
	close(in[0]);
	close(out[1]);
	close(err[1]);
	if (pid < 0) {
		close(in[1]);
		close(out[0]);
		close(err[0]);
		return result;
	}
	result.started = true;
	// feed stdin and read both pipes without deadlocking on a full one
	signal(SIGPIPE, SIG_IGN);
	size_t written = 0;
	if (input.empty()) {
		close(in[1]);
		in[1] = -1;
	} else {
		fcntl(in[1], F_SETFL, O_NONBLOCK);
	}
	char buffer[16384];
	bool out_open = true, err_open = true;
	while (out_open || err_open) {
		pollfd fds[3];
		int n = 0;
		if (out_open) fds[n++] = { out[0], POLLIN, 0 };
		if (err_open) fds[n++] = { err[0], POLLIN, 0 };
		if (in[1] >= 0) fds[n++] = { in[1], POLLOUT, 0 };
		if (poll(fds, static_cast<nfds_t>(n), -1) < 0) {
			if (errno == EINTR) continue;
			break;
		}
		for (int i = 0; i < n; ++i) {
			if (!fds[i].revents) continue;
			if (fds[i].fd == in[1]) {
				const ssize_t w = ::write(in[1], input.data() + written, input.size() - written);
				if (w > 0) written += static_cast<size_t>(w);
				if (w < 0 && errno != EAGAIN) written = input.size();
				if (written >= input.size()) {
					close(in[1]);
					in[1] = -1;
				}
				continue;
			}
			const ssize_t r = read(fds[i].fd, buffer, sizeof(buffer));
			if (r > 0) (fds[i].fd == out[0] ? result.out : result.err).append(buffer, static_cast<size_t>(r));
			else if (r == 0 || errno != EINTR) {
				if (fds[i].fd == out[0]) out_open = false;
				else err_open = false;
			}
		}
	}
	if (in[1] >= 0) close(in[1]);
	close(out[0]);
	close(err[0]);
	result.exit_code = wait_exit(pid);
	return result;
}

namespace {

// The last owner can let the process go from its own exit callback (on its reader thread): that
// thread cannot be joined from itself, and has nothing left to do after the callback, so it is let go.
void finish(std::thread& t) {
	if (!t.joinable()) return;
	if (t.get_id() == std::this_thread::get_id()) t.detach();
	else t.join();
}

class PosixProcess final : public Process {
public:
	~PosixProcess() override {
		terminate();
		// a program that ignores SIGTERM (or is stuck) would keep the reader, and whoever destroys
		// this (the UI thread), waiting for ever: 2 s to end, then SIGKILL
		for (int i = 0; i < 40 && running_; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
		if (running_) {
			kill();
			// what it started may still hold stdout: the reader gives up at its next quiet poll
			for (int i = 0; i < 10 && running_; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
			out_stop_ = true;
		}
		finish(reader_);
		err_stop_ = true;
		finish(err_reader_);
		if (in_ >= 0) close(in_);
	}
	bool launch(const std::vector<std::string>& argv, const fs::path& cwd, const std::vector<std::string>& env,
		std::function<void(std::string_view)> on_output, std::function<void(int)> on_exit,
		std::function<void(std::string_view)> on_stderr, bool tree = false) {
		group_ = tree;
		int in[2], out[2], err[2] = { -1, -1 };
		const bool separate = static_cast<bool>(on_stderr);
		if (make_pipe(in) || make_pipe(out) || (separate && make_pipe(err))) return false;
		const int close_fds[] = { in[1], out[0], err[0] };
		pid_ = spawn_child(argv, cwd, in[0], out[1], separate ? err[1] : out[1], env, close_fds, separate ? 3 : 2, tree);
		close(in[0]);
		close(out[1]);
		if (separate) close(err[1]);
		if (pid_ < 0) {
			close(in[1]);
			close(out[0]);
			if (separate) close(err[0]);
			return false;
		}
		if (separate) {
			// polled like stdout: a program it left behind (its own session, out of the tree) may hold
			// stderr open for ever, and the destructor joins this thread
			err_reader_ = std::thread([this, fd = err[0], on_stderr = std::move(on_stderr)] {
				char buffer[8192];
				for (;;) {
					pollfd p{ fd, POLLIN, 0 };
					const int ready = poll(&p, 1, 250);
					if (ready < 0 && errno != EINTR) break;
					if (ready <= 0) {
						if (err_stop_) break;
						continue;
					}
					const ssize_t r = read(fd, buffer, sizeof(buffer));
					if (r > 0) on_stderr(std::string_view(buffer, static_cast<size_t>(r)));
					else if (r == 0 || errno != EINTR) break;
				}
				close(fd);
			});
		}
		signal(SIGPIPE, SIG_IGN);
		in_ = in[1];
		running_ = true;
		// The exit is reported once its stdout ends. A program it started in the background may hold that
		// pipe after it ended (a daemon that kept the descriptor): then its own end ends the reading, a
		// moment after it (reaped here, the pipe given up).
		reader_ = std::thread([this, fd = out[0], on_output = std::move(on_output), on_exit = std::move(on_exit)] {
			char buffer[16384];
			bool reaped = false;
			int code = -1;
			int quiet_after_exit = 0; // polls of 250 ms with nothing to read since it ended
			for (;;) {
				pollfd p{ fd, POLLIN, 0 };
				const int ready = poll(&p, 1, 250);
				if (ready < 0) {
					if (errno == EINTR) continue;
					break;
				}
				if (ready == 0) {
					if (out_stop_) break;
					if (!reaped) {
						int status = 0;
						const pid_t w = waitpid(pid_, &status, WNOHANG);
						if (w == pid_) {
							reaped = true;
							code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
						}
					} else if (++quiet_after_exit >= 8) {
						break; // ended 2 s ago, the pipe still held by what it left
					}
					continue;
				}
				const ssize_t r = read(fd, buffer, sizeof(buffer));
				if (r > 0) {
					on_output(std::string_view(buffer, static_cast<size_t>(r)));
					quiet_after_exit = 0;
				} else if (r == 0 || errno != EINTR) break;
			}
			close(fd);
			if (!reaped) code = wait_exit(pid_);
			running_ = false;
			if (on_exit) on_exit(code);
		});
		return true;
	}
	bool write(std::string_view data) override {
		std::lock_guard lock(write_mutex_);
		size_t done = 0;
		while (running_ && done < data.size()) {
			const ssize_t w = ::write(in_, data.data() + done, data.size() - done);
			if (w < 0) {
				if (errno == EINTR) continue;
				return false;
			}
			done += static_cast<size_t>(w);
		}
		return done == data.size();
	}
	void close_input() override {
		std::lock_guard lock(write_mutex_);
		if (in_ >= 0) close(in_);
		in_ = -1;
	}
	void terminate() override {
		if (running_ && pid_ > 0) ::kill(group_ ? -pid_ : pid_, SIGTERM); // a tree: its whole process group
	}
	void kill() override {
		if (running_ && pid_ > 0) ::kill(group_ ? -pid_ : pid_, SIGKILL);
	}
	bool running() const override { return running_; }
	long long pid() const override { return pid_; }

private:
	bool group_ = false;
	pid_t pid_ = -1;
	int in_ = -1;
	std::atomic<bool> err_stop_{ false }; // the stderr reader ends at its next quiet poll
	std::atomic<bool> out_stop_{ false }; // so does the stdout one (killed, the pipe held by what it left)
	std::thread reader_, err_reader_;
	std::atomic<bool> running_{ false };
	std::mutex write_mutex_;
};

} // namespace

std::unique_ptr<Process> Process::spawn(const std::vector<std::string>& argv, const fs::path& cwd,
	std::function<void(std::string_view)> on_output, std::function<void(int)> on_exit, const std::vector<std::string>& extra_env,
	std::function<void(std::string_view)> on_stderr) {
	if (is_remote_cwd(cwd)) return remote_spawn(argv, cwd, std::move(on_output), std::move(on_exit), extra_env, std::move(on_stderr));
	auto process = std::make_unique<PosixProcess>();
	if (argv.empty() || !process->launch(argv, cwd, extra_env, std::move(on_output), std::move(on_exit), std::move(on_stderr))) return nullptr;
	return process;
}

std::unique_ptr<Process> Process::spawn_tree(const std::vector<std::string>& argv, const fs::path& cwd,
	std::function<void(std::string_view)> on_output, std::function<void(int)> on_exit, const std::vector<std::string>& extra_env,
	std::function<void(std::string_view)> on_stderr) {
	if (is_remote_cwd(cwd)) return remote_spawn(argv, cwd, std::move(on_output), std::move(on_exit), extra_env, std::move(on_stderr));
	auto process = std::make_unique<PosixProcess>();
	if (argv.empty() || !process->launch(argv, cwd, extra_env, std::move(on_output), std::move(on_exit), std::move(on_stderr), true)) return nullptr;
	return process;
}

bool process_alive(long long pid) { return pid > 0 && (::kill(static_cast<pid_t>(pid), 0) == 0 || errno == EPERM); }

long long process_started(long long pid) {
	if (pid <= 0) return 0;
#if defined(__APPLE__)
	proc_bsdinfo info{};
	if (proc_pidinfo(static_cast<int>(pid), PROC_PIDTBSDINFO, 0, &info, sizeof(info)) != static_cast<int>(sizeof(info))) return 0;
	return static_cast<long long>(info.pbi_start_tvsec);
#elif defined(__linux__)
	// /proc/<pid>/stat field 22: clock ticks after boot; /proc/stat btime: the boot
	std::FILE* f = std::fopen(("/proc/" + std::to_string(pid) + "/stat").c_str(), "r");
	if (!f) return 0;
	char buffer[1024];
	const size_t n = std::fread(buffer, 1, sizeof(buffer) - 1, f);
	std::fclose(f);
	buffer[n] = 0;
	const char* p = std::strrchr(buffer, ')');
	if (!p) return 0;
	unsigned long long ticks = 0;
	int field = 2;
	for (const char* c = p + 1; *c && field < 22; ++c)
		if (*c == ' ' && ++field == 22) ticks = std::strtoull(c + 1, nullptr, 10);
	long long boot = 0;
	if (std::FILE* s = std::fopen("/proc/stat", "r")) {
		char line[256];
		while (std::fgets(line, sizeof(line), s))
			if (std::strncmp(line, "btime ", 6) == 0) boot = std::atoll(line + 6);
		std::fclose(s);
	}
	const long hz = sysconf(_SC_CLK_TCK);
	return boot > 0 && hz > 0 ? boot + static_cast<long long>(ticks / static_cast<unsigned long long>(hz)) : 0;
#else
	return 0;
#endif
}

bool kill_process_tree(long long pid) {
	if (!process_alive(pid)) return false;
	const pid_t p = static_cast<pid_t>(pid);
	const bool leads = getpgid(p) == p; // spawn_tree: the engine leads its own group
	auto signal_all = [&](int sig) { leads ? ::kill(-p, sig) : ::kill(p, sig); };
	signal_all(SIGTERM);
	for (int i = 0; i < 20 && process_alive(pid); ++i) usleep(50 * 1000);
	signal_all(SIGKILL);
	return true;
}

std::unique_ptr<Process> Process::spawn_tree(const std::vector<std::string>& argv, const fs::path& cwd,
	std::function<void(std::string_view)> on_output, std::function<void(int)> on_exit, const std::vector<std::string>& extra_env) {
	if (is_remote_cwd(cwd)) return remote_spawn(argv, cwd, std::move(on_output), std::move(on_exit), extra_env, {});
	auto process = std::make_unique<PosixProcess>();
	if (argv.empty() || !process->launch(argv, cwd, extra_env, std::move(on_output), std::move(on_exit), {}, true)) return nullptr;
	return process;
}

#endif

#ifdef _WIN32

long long Process::spawn_detached(const std::vector<std::string>& argv, const fs::path& cwd, const fs::path& log, const std::vector<std::string>& unset_env) {
	if (is_remote_cwd(cwd)) return 0;
	(void)log; // nothing is inherited: the program writes its own log
	if (argv.empty()) return 0;
	std::wstring block;
	if (wchar_t* env = GetEnvironmentStringsW()) {
		for (const wchar_t* p = env; *p; p += wcslen(p) + 1) {
			const std::wstring entry(p);
			bool drop = false;
			for (const std::string& name : unset_env) {
				const std::wstring prefix = widen(name) + L"=";
				drop = drop || (entry.size() >= prefix.size() && lower(entry.substr(0, prefix.size())) == lower(prefix));
			}
			if (!drop) block.append(entry).push_back(L'\0');
		}
		FreeEnvironmentStringsW(env);
	}
	block.push_back(L'\0');
	std::wstring line = windows_command_line(argv);
	const std::wstring dir = cwd.empty() ? std::wstring() : cwd.wstring();
	STARTUPINFOW si{};
	si.cb = sizeof(si);
	si.dwFlags = STARTF_USESHOWWINDOW;
	si.wShowWindow = SW_HIDE;
	PROCESS_INFORMATION info{};
	const DWORD flags = DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT;
	BOOL ok = CreateProcessW(nullptr, line.data(), nullptr, nullptr, FALSE, flags | CREATE_BREAKAWAY_FROM_JOB, block.data(),
		dir.empty() ? nullptr : dir.c_str(), &si, &info);
	// a job that does not allow breaking away (ERROR_ACCESS_DENIED): started inside it
	if (!ok) ok = CreateProcessW(nullptr, line.data(), nullptr, nullptr, FALSE, flags, block.data(), dir.empty() ? nullptr : dir.c_str(), &si, &info);
	if (!ok) return 0;
	const long long pid = static_cast<long long>(info.dwProcessId);
	CloseHandle(info.hThread);
	CloseHandle(info.hProcess);
	return pid;
}

std::wstring Process::windows_command_line(const std::vector<std::string>& argv) {
	if (argv.empty()) return {};
	const std::wstring found = find_program(widen(argv[0]));
	std::vector<std::string> resolved = argv;
	if (!found.empty()) resolved[0] = narrow(found);
	const std::wstring inner = command_line(resolved);
	const std::wstring ext = found.empty() ? std::wstring() : lower(std::filesystem::path(found).extension().wstring());
	if (ext != L".cmd" && ext != L".bat") return inner;
	// cmd.exe /s /c "<line>": /s drops the outer quotes and keeps the ones inside
	std::wstring comspec = env_var(L"COMSPEC");
	if (comspec.empty()) comspec = L"cmd.exe";
	std::wstring line;
	append_quoted(line, comspec);
	return line + L" /d /s /c \"" + inner + L"\"";
}

std::string Process::which(const std::string& program) {
	const std::wstring found = find_program(widen(program));
	return found == widen(program) && !is_file(found) ? std::string() : narrow(found);
}

#else

long long Process::spawn_detached(const std::vector<std::string>& argv, const fs::path& cwd, const fs::path& log, const std::vector<std::string>& unset_env) {
	if (is_remote_cwd(cwd)) return 0;
	if (argv.empty()) return 0;
	// everything is ready before fork: the child of a threaded process may only make
	// async-signal-safe calls (no allocation, no locks) until exec
	std::string program = argv[0];
	if (program.find('/') == std::string::npos) program = which(program);
	if (program.empty()) return 0;
	std::vector<std::string> env;
	for (char** e = environ; e && *e; ++e) {
		const std::string_view entry(*e);
		bool drop = false;
		for (const std::string& name : unset_env) drop = drop || (entry.size() > name.size() && entry.starts_with(name) && entry[name.size()] == '=');
		if (!drop) env.emplace_back(entry);
	}
	auto c_args = c_strings(argv);
	auto c_env = c_strings(env);
	const std::string dir = cwd.empty() ? std::string("/") : cwd.string();
	const int null_fd = ::open("/dev/null", O_RDWR | O_CLOEXEC);
	if (null_fd < 0) return 0;
	int out_fd = log.empty() ? -1 : ::open(log.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
	if (out_fd < 0) out_fd = null_fd;
	int report[2]; // the grandchild's pid, from the middle child
	if (make_pipe(report) != 0) {
		::close(null_fd);
		if (out_fd != null_fd) ::close(out_fd);
		return 0;
	}
	long max_fd = sysconf(_SC_OPEN_MAX);
	if (max_fd < 0 || max_fd > 65536) max_fd = 65536;
	const pid_t middle = fork();
	if (middle == 0) {
		// the middle child: a session of its own (no controlling terminal, out of the editor's
		// process group), then the program in a child of it, and gone: init adopts the program
		setsid();
		struct sigaction ignore{};
		ignore.sa_handler = SIG_IGN;
		sigaction(SIGHUP, &ignore, nullptr);
		const pid_t child = fork();
		if (child == 0) {
			struct sigaction dfl{};
			dfl.sa_handler = SIG_DFL;
			sigaction(SIGPIPE, &dfl, nullptr);
			sigset_t none;
			sigemptyset(&none);
			sigprocmask(SIG_SETMASK, &none, nullptr);
			dup2(null_fd, 0);
			dup2(out_fd, 1);
			dup2(out_fd, 2);
			for (long fd = 3; fd < max_fd; ++fd) ::close(static_cast<int>(fd));
			if (chdir(dir.c_str()) != 0 && chdir("/") != 0) _exit(127);
			execve(program.c_str(), c_args.data(), c_env.data());
			_exit(127);
		}
		const long long value = child;
		ssize_t written = ::write(report[1], &value, sizeof(value));
		(void)written;
		_exit(child > 0 ? 0 : 1);
	}
	::close(report[1]);
	::close(null_fd);
	if (out_fd != null_fd) ::close(out_fd);
	long long pid = 0;
	if (middle > 0) {
		long long value = 0;
		ssize_t n;
		while ((n = ::read(report[0], &value, sizeof(value))) < 0 && errno == EINTR) {}
		if (n == static_cast<ssize_t>(sizeof(value)) && value > 0) pid = value;
		wait_exit(middle);
	}
	::close(report[0]);
	return pid;
}

std::string Process::which(const std::string& program) {
	if (program.find('/') != std::string::npos) return access(program.c_str(), X_OK) == 0 ? program : std::string();
	const char* path = std::getenv("PATH");
	std::string_view list = path ? path : "/usr/bin:/bin";
	while (!list.empty()) {
		const size_t colon = list.find(':');
		const std::string dir(list.substr(0, colon));
		list = colon == std::string_view::npos ? std::string_view() : list.substr(colon + 1);
		if (dir.empty()) continue;
		const std::string candidate = dir + "/" + program;
		if (access(candidate.c_str(), X_OK) == 0) return candidate;
	}
	return {};
}

#endif

void Process::end_children_with_editor() {
#ifdef _WIN32
	static HANDLE job = nullptr; // held for the process's life: closed by the OS when it ends, which kills the job
	if (job) return;
	job = CreateJobObjectW(nullptr, nullptr);
	if (!job) return;
	JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
	// BREAKAWAY_OK: spawn_detached (the routines' service) leaves it and outlives the editor
	limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_BREAKAWAY_OK;
	SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
	// fails when the editor already runs in a job that forbids nesting: then as before
	if (!AssignProcessToJobObject(job, GetCurrentProcess())) {
		CloseHandle(job);
		job = nullptr;
	}
#endif
}

void Process::exit_watchdog(int seconds) {
	std::thread([seconds] {
		std::this_thread::sleep_for(std::chrono::seconds(seconds));
		std::fprintf(stderr, "odin: shutdown still running after %d s: the process ends now\n", seconds);
		std::fflush(stderr);
#ifdef _WIN32
		TerminateProcess(GetCurrentProcess(), 0);
#else
		::_exit(0);
#endif
	}).detach();
}

} // namespace ed
