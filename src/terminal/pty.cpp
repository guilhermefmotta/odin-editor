#include "terminal/pty.hpp"

#include "core/process.hpp"

#include <algorithm>
#include <atomic>
#include <cstdlib>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <util.h>
#elif defined(__linux__)
#include <pty.h>
#else
#include <libutil.h>
#endif
extern char** environ;
#endif

namespace ed {

#ifdef _WIN32

// ---------------------------------------------------------------------------
//  Windows: ConPTY. The functions are looked up at run time so the program
//  also starts (without a terminal) on systems or SDKs that lack them.
// ---------------------------------------------------------------------------

namespace {

using HPCON_ = void*;
using CreatePseudoConsoleFn = HRESULT(WINAPI*)(COORD, HANDLE, HANDLE, DWORD, HPCON_*);
using ResizePseudoConsoleFn = HRESULT(WINAPI*)(HPCON_, COORD);
using ClosePseudoConsoleFn = void(WINAPI*)(HPCON_);
constexpr DWORD_PTR kAttributePseudoConsole = 0x00020016; // PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE

struct ConPtyApi {
	CreatePseudoConsoleFn create = nullptr;
	ResizePseudoConsoleFn resize = nullptr;
	ClosePseudoConsoleFn close = nullptr;
	ConPtyApi() {
		if (HMODULE kernel = GetModuleHandleW(L"kernel32.dll")) {
			create = reinterpret_cast<CreatePseudoConsoleFn>(GetProcAddress(kernel, "CreatePseudoConsole"));
			resize = reinterpret_cast<ResizePseudoConsoleFn>(GetProcAddress(kernel, "ResizePseudoConsole"));
			close = reinterpret_cast<ClosePseudoConsoleFn>(GetProcAddress(kernel, "ClosePseudoConsole"));
		}
	}
	bool available() const { return create && resize && close; }
};

const ConPtyApi& api() {
	static const ConPtyApi instance;
	return instance;
}

std::wstring widen(std::string_view s) {
	if (s.empty()) return {};
	const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
	std::wstring w(static_cast<size_t>(n), L'\0');
	MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
	return w;
}

COORD coord(int rows, int cols) { return { static_cast<SHORT>(std::max(cols, 1)), static_cast<SHORT>(std::max(rows, 1)) }; }

class ConPty final : public Pty {
public:
	~ConPty() override {
		hang_up();
		if (process_) {
			if (WaitForSingleObject(process_, 200) != WAIT_OBJECT_0) TerminateProcess(process_, 1);
			CloseHandle(process_);
		}
		if (in_write_) CloseHandle(in_write_);
		if (out_read_) CloseHandle(out_read_);
	}

	bool start(const std::vector<std::string>& argv, const fs::path& cwd, const std::vector<std::string>& env, int rows, int cols) {
		if (!api().available()) return false;
		HANDLE pty_in_read = nullptr, pty_out_write = nullptr;
		if (!CreatePipe(&pty_in_read, &in_write_, nullptr, 0)) return false;
		if (!CreatePipe(&out_read_, &pty_out_write, nullptr, 0)) {
			CloseHandle(pty_in_read);
			return false;
		}
		const HRESULT hr = api().create(coord(rows, cols), pty_in_read, pty_out_write, 0, &hpc_);
		// ConPTY duplicated its ends; ours must go so that EOF is seen later
		CloseHandle(pty_in_read);
		CloseHandle(pty_out_write);
		if (FAILED(hr)) {
			hpc_ = nullptr;
			return false;
		}
		SIZE_T size = 0;
		InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
		std::vector<char> attributes(size);
		auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
		if (!InitializeProcThreadAttributeList(list, 1, 0, &size) ||
			!UpdateProcThreadAttribute(list, 0, kAttributePseudoConsole, hpc_, sizeof(hpc_), nullptr, nullptr)) {
			return false;
		}
		STARTUPINFOEXW si{};
		si.StartupInfo.cb = sizeof(si);
		si.lpAttributeList = list;
		// PATH x PATHEXT lookup, .cmd through cmd.exe (claude installed by npm)
		std::wstring line = Process::windows_command_line(argv);
		// environment: inherited + overrides (a fresh block, our process stays untouched)
		std::wstring block;
		if (wchar_t* inherited = GetEnvironmentStringsW()) {
			for (const wchar_t* p = inherited; *p; p += wcslen(p) + 1) {
				const std::wstring entry(p);
				const bool overridden = std::any_of(env.begin(), env.end(), [&](const std::string& e) {
					const size_t eq = e.find('=');
					return eq != std::string::npos && entry.compare(0, eq + 1, widen(e.substr(0, eq + 1))) == 0;
				});
				if (!overridden) block.append(entry).push_back(L'\0');
			}
			FreeEnvironmentStringsW(inherited);
		}
		for (const auto& e : env) block.append(widen(e)).push_back(L'\0');
		block.push_back(L'\0');
		const std::wstring dir = cwd.empty() ? std::wstring() : cwd.wstring();
		PROCESS_INFORMATION pi{};
		const BOOL created = CreateProcessW(nullptr, line.data(), nullptr, nullptr, FALSE,
			EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT, block.data(), dir.empty() ? nullptr : dir.c_str(),
			&si.StartupInfo, &pi);
		DeleteProcThreadAttributeList(list);
		if (!created) return false;
		CloseHandle(pi.hThread);
		process_ = pi.hProcess;
		return true;
	}

	ReadResult read(char* buffer, size_t size, int timeout_ms) override {
		// synchronous pipes: poll with a short sleep so the reader can notice the end
		for (int waited = 0;; waited += 5) {
			DWORD available = 0;
			if (!PeekNamedPipe(out_read_, nullptr, 0, nullptr, &available, nullptr)) return { 0, true };
			if (available > 0) {
				DWORD got = 0;
				if (!ReadFile(out_read_, buffer, std::min<DWORD>(available, static_cast<DWORD>(size)), &got, nullptr)) return { 0, true };
				return { got, false };
			}
			if (process_ && WaitForSingleObject(process_, 0) == WAIT_OBJECT_0) return { 0, true };
			if (waited >= timeout_ms) return { 0, false };
			Sleep(5);
		}
	}

	bool write(std::string_view data) override {
		while (!data.empty()) {
			DWORD written = 0;
			if (!WriteFile(in_write_, data.data(), static_cast<DWORD>(std::min<size_t>(data.size(), 1 << 20)), &written, nullptr)) return false;
			data.remove_prefix(written);
		}
		return true;
	}

	void resize(int rows, int cols) override {
		if (hpc_) api().resize(hpc_, coord(rows, cols));
	}

	// closing the pseudo console ends the client and breaks both pipes
	void hang_up() override {
		if (hpc_) {
			api().close(hpc_);
			hpc_ = nullptr;
		}
	}

private:
	HPCON_ hpc_ = nullptr;
	HANDLE in_write_ = nullptr, out_read_ = nullptr, process_ = nullptr;
};

} // namespace

std::vector<std::string> Pty::default_shell() {
	if (const char* comspec = std::getenv("COMSPEC"); comspec && *comspec) return { comspec };
	return { "cmd.exe" };
}

std::unique_ptr<Pty> Pty::spawn(const std::vector<std::string>& argv, const fs::path& cwd, const std::vector<std::string>& env,
	int rows, int cols) {
	if (is_remote_cwd(cwd)) return nullptr; // a remote folder: the terminal goes through its Host
	auto pty = std::make_unique<ConPty>();
	if (argv.empty() || !pty->start(argv, cwd, env, rows, cols)) return nullptr;
	return pty;
}

#else

// ---------------------------------------------------------------------------
//  POSIX: forkpty + execve. The master fd is non-blocking; reads poll with a
//  timeout so the reader thread can notice the end.
// ---------------------------------------------------------------------------

namespace {

std::string resolve_executable(const std::string& name) {
	if (name.find('/') != std::string::npos) return name;
	const char* path = std::getenv("PATH");
	std::string dirs = path && *path ? path : "/usr/bin:/bin";
	size_t start = 0;
	while (start <= dirs.size()) {
		size_t end = dirs.find(':', start);
		if (end == std::string::npos) end = dirs.size();
		const std::string dir = dirs.substr(start, end - start);
		const std::string full = (dir.empty() ? "." : dir) + "/" + name;
		if (access(full.c_str(), X_OK) == 0) return full;
		start = end + 1;
	}
	return {};
}

class PosixPty final : public Pty {
public:
	~PosixPty() override {
		hang_up();
		if (pid_ > 0 && !reaped_) {
			// a short grace, then SIGKILL
			for (int i = 0; i < 40 && !reap(); ++i) usleep(5000);
			if (!reaped_) {
				kill(-pid_, SIGKILL);
				kill(pid_, SIGKILL);
				int status = 0;
				waitpid(pid_, &status, 0);
			}
		}
		if (fd_ >= 0) close(fd_);
	}

	bool start(const std::vector<std::string>& argv, const fs::path& cwd, const std::vector<std::string>& env, int rows, int cols) {
		// everything the child needs is built before fork: only async-signal-safe calls after it
		const std::string exe = resolve_executable(argv[0]);
		if (exe.empty()) return false;
		std::vector<char*> args;
		for (const auto& a : argv) args.push_back(const_cast<char*>(a.c_str()));
		args.push_back(nullptr);
		std::vector<std::string> environment;
		for (char** e = environ; e && *e; ++e) {
			const std::string_view entry(*e);
			const bool overridden = std::any_of(env.begin(), env.end(), [&](const std::string& o) {
				const size_t eq = o.find('=');
				return eq != std::string::npos && entry.substr(0, eq + 1) == std::string_view(o).substr(0, eq + 1);
			});
			if (!overridden) environment.emplace_back(entry);
		}
		environment.insert(environment.end(), env.begin(), env.end());
		std::vector<char*> envp;
		for (auto& e : environment) envp.push_back(e.data());
		envp.push_back(nullptr);
		const std::string dir = cwd.string();

		winsize size{};
		size.ws_row = static_cast<unsigned short>(std::max(rows, 1));
		size.ws_col = static_cast<unsigned short>(std::max(cols, 1));
		int master = -1;
		const pid_t pid = forkpty(&master, nullptr, nullptr, &size);
		if (pid < 0) return false;
		if (pid == 0) {
			// child: undo what the editor set (an ignored SIGPIPE makes `yes | head` spin)
			const int signals[] = { SIGPIPE, SIGINT, SIGQUIT, SIGTERM, SIGHUP, SIGCHLD, SIGTSTP, SIGTTIN, SIGTTOU };
			for (int s : signals) signal(s, SIG_DFL);
			sigset_t empty;
			sigemptyset(&empty);
			sigprocmask(SIG_SETMASK, &empty, nullptr);
			// do not leak the editor's descriptors (pipes of language servers, other terminals)
			for (int fd = 3; fd < 1024; ++fd) close(fd);
			if (!dir.empty() && chdir(dir.c_str()) != 0) _exit(126);
			execve(exe.c_str(), args.data(), envp.data());
			_exit(127);
		}
		pid_ = pid;
		fd_ = master;
		fcntl(fd_, F_SETFL, fcntl(fd_, F_GETFL) | O_NONBLOCK);
		fcntl(fd_, F_SETFD, FD_CLOEXEC);
		return true;
	}

	ReadResult read(char* buffer, size_t size, int timeout_ms) override {
		pollfd pfd{ fd_, POLLIN, 0 };
		const int r = poll(&pfd, 1, timeout_ms);
		if (r < 0) return { 0, errno != EINTR };
		if (r == 0) return { 0, false };
		const ssize_t got = ::read(fd_, buffer, size);
		if (got > 0) return { static_cast<size_t>(got), false };
		if (got < 0 && (errno == EAGAIN || errno == EINTR)) return { 0, false };
		return { 0, true }; // 0: EOF; EIO: the slave side closed (Linux)
	}

	bool write(std::string_view data) override {
		while (!data.empty()) {
			const ssize_t w = ::write(fd_, data.data(), data.size());
			if (w > 0) {
				data.remove_prefix(static_cast<size_t>(w));
				continue;
			}
			if (w < 0 && (errno == EAGAIN || errno == EINTR)) {
				if (hung_up_) return false;
				pollfd pfd{ fd_, POLLOUT, 0 };
				poll(&pfd, 1, 50);
				continue;
			}
			return false;
		}
		return true;
	}

	void resize(int rows, int cols) override {
		winsize size{};
		size.ws_row = static_cast<unsigned short>(std::max(rows, 1));
		size.ws_col = static_cast<unsigned short>(std::max(cols, 1));
		ioctl(fd_, TIOCSWINSZ, &size);
	}

	void hang_up() override {
		if (pid_ <= 0 || reaped_ || hung_up_) return;
		hung_up_ = true;
		kill(-pid_, SIGHUP);
		kill(pid_, SIGHUP);
	}

	bool busy() const override {
		if (fd_ < 0 || pid_ <= 0 || reaped_) return false;
		const pid_t group = tcgetpgrp(fd_);
		return group > 0 && group != pid_;
	}

private:
	bool reap() {
		int status = 0;
		const pid_t r = waitpid(pid_, &status, WNOHANG);
		if (r == pid_ || r < 0) reaped_ = true;
		return reaped_;
	}

	pid_t pid_ = -1;
	int fd_ = -1;
	bool reaped_ = false;
	std::atomic<bool> hung_up_{ false };
};

} // namespace

std::vector<std::string> Pty::default_shell() {
	const char* shell = std::getenv("SHELL");
	std::string sh = shell && *shell ? shell : "/bin/sh";
#ifdef __APPLE__
	return { sh, "-l" }; // a login shell, as Terminal.app starts
#else
	return { sh };
#endif
}

std::unique_ptr<Pty> Pty::spawn(const std::vector<std::string>& argv, const fs::path& cwd, const std::vector<std::string>& env,
	int rows, int cols) {
	if (is_remote_cwd(cwd)) return nullptr; // a remote folder: the terminal goes through its Host
	auto pty = std::make_unique<PosixPty>();
	if (argv.empty() || !pty->start(argv, cwd, env, rows, cols)) return nullptr;
	return pty;
}

#endif

} // namespace ed
