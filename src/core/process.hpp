// Child processes with pipes, portable (POSIX posix_spawn / Win32 CreateProcess).
#pragma once

#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace ed {

namespace fs = std::filesystem;

struct ProcessResult {
	bool started = false;
	int exit_code = -1;
	std::string out, err;
};

// A remote path (ssh://host/..., wsl://distro/...: docs/remote.md) is never a local folder: no local
// program runs in one (run / spawn refuse it), whatever module asks.
bool is_remote_cwd(const fs::path& cwd);

class Process;

// Remote development, phase 2 (docs/remote.md, "Processes on a remote"): a command whose cwd is a
// remote path runs on that target through its Host when routing is installed (remote/routing);
// without it (the remote server itself, tests) such a command does not start, as before.
struct RemoteProcessRouting {
	std::function<ProcessResult(const std::vector<std::string>& argv, const fs::path& cwd, std::string_view input)> run;
	std::function<std::unique_ptr<Process>(const std::vector<std::string>& argv, const fs::path& cwd, std::function<void(std::string_view)> on_output,
		std::function<void(int)> on_exit, const std::vector<std::string>& extra_env, std::function<void(std::string_view)> on_stderr)>
		spawn;
};

class Process {
public:
	static void set_remote_routing(RemoteProcessRouting routing);

	// Runs to completion and collects stdout / stderr. Blocks: call it from a
	// worker thread (run_async). argv[0] is looked up in PATH.
	static ProcessResult run(const std::vector<std::string>& argv, const fs::path& cwd, std::string_view input = {});

	// A long-running child with stdin / stdout pipes (language servers, debug
	// adapters). Output arrives on a reader thread through `on_output`; call
	// post_ui from there to touch the interface. With `on_stderr`, stderr has a
	// pipe and reader of its own (required for framed protocols such as LSP);
	// without it, stderr is merged into stdout.
	static std::unique_ptr<Process> spawn(const std::vector<std::string>& argv, const fs::path& cwd,
		std::function<void(std::string_view chunk)> on_output, std::function<void(int exit_code)> on_exit,
		const std::vector<std::string>& extra_env = {}, std::function<void(std::string_view chunk)> on_stderr = {});

	// spawn() for a program that starts programs of its own (go run, mvnw, gradlew, a dev
	// server): terminate() stops the whole tree (POSIX: its process group; Windows: a job
	// object, which also ends the tree when the editor exits). stderr merged into stdout.
	static std::unique_ptr<Process> spawn_tree(const std::vector<std::string>& argv, const fs::path& cwd,
		std::function<void(std::string_view chunk)> on_output, std::function<void(int exit_code)> on_exit,
		const std::vector<std::string>& extra_env = {});
	// spawn_tree() with stderr on a pipe of its own (`on_stderr`): the AI engines' sessions (a CLI that
	// starts MCP servers, shells, node behind a .cmd): stop / kill reach the whole tree
	static std::unique_ptr<Process> spawn_tree(const std::vector<std::string>& argv, const fs::path& cwd,
		std::function<void(std::string_view chunk)> on_output, std::function<void(int exit_code)> on_exit,
		const std::vector<std::string>& extra_env, std::function<void(std::string_view chunk)> on_stderr);
	// A program that outlives the editor (the routines' background service): no pipes, nothing
	// inherited (handles / descriptors), no tie to the editor's session. POSIX: a double fork,
	// setsid, SIGHUP ignored, stdin from /dev/null, stdout / stderr appended to `log` (/dev/null
	// when empty), every other descriptor closed, then exec; nobody waits for it (init reaps it).
	// Windows: DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP | CREATE_NO_WINDOW and out of the
	// editor's job (CREATE_BREAKAWAY_FROM_JOB, without it when the job does not allow it).
	// `unset_env`: variables of the editor the program must not see. Returns its pid (0: failed).
	static long long spawn_detached(const std::vector<std::string>& argv, const fs::path& cwd, const fs::path& log = {},
		const std::vector<std::string>& unset_env = {});
	// The editor's own process: every program it starts ends with it (Windows: the editor joins a job
	// with KILL_ON_JOB_CLOSE, so engines, language servers, terminals and the plugin host it started go
	// when it exits or is killed, and nothing left behind holds its files; spawn_detached still breaks
	// away). POSIX: nothing (children in their own group are stopped by their owners). Call once, early.
	static void end_children_with_editor();
	// Ends the process after `seconds` when it is still running (a shutdown stuck on a thread, a pipe or
	// a child): what was to be saved was saved before the call; the OS releases every lock it held.
	static void exit_watchdog(int seconds);
	// the full path of a program found in PATH (Windows: with PATHEXT), empty when it is not there
	static std::string which(const std::string& program);
#ifdef _WIN32
	// The command line CreateProcessW runs for argv: argv[0] without a folder is
	// looked up in PATH with the extensions of PATHEXT (git -> git.exe, claude ->
	// claude.cmd from npm), and a .cmd / .bat goes through cmd.exe /d /s /c
	// (CreateProcess cannot start them). Used by the terminal's ConPTY too.
	static std::wstring windows_command_line(const std::vector<std::string>& argv);
#endif

	virtual ~Process() = default;
	virtual bool write(std::string_view data) = 0;
	// its stdin ends (the program reads end of file); write() fails from then on
	virtual void close_input() {}
	virtual void terminate() = 0;
	// terminate() that cannot be ignored (POSIX: SIGKILL to the tree's group; Windows: the job ends either way)
	virtual void kill() { terminate(); }
	virtual bool running() const = 0;
	// its process id (0: none / not local: a remote one)
	virtual long long pid() const { return 0; }
};

// a local process `pid` still runs (not a zombie waiting to be reaped is not told apart on POSIX)
bool process_alive(long long pid);
// another window's engine (LIVE BOTS): the process and what it started end. POSIX: its group when it leads
// one (spawn_tree), else the process; Windows: taskkill /T /F. False when nothing was there.
bool kill_process_tree(long long pid);
// when that process started (Unix seconds), 0 when unknown: a pid read from a file is checked against it
// (the pid of an ended process may be another program's by now)
long long process_started(long long pid);

} // namespace ed
