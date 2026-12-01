// A pseudo-terminal with a child process: forkpty on macOS / Linux / BSD,
// ConPTY (CreatePseudoConsole, Windows 10 1809+) on Windows.
#pragma once

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace ed {

namespace fs = std::filesystem;

class Pty {
public:
	struct ReadResult {
		size_t bytes = 0;
		bool eof = false; // the child side is gone
	};

	// argv[0] is looked up in PATH; env holds "NAME=value" overrides of the inherited environment
	static std::unique_ptr<Pty> spawn(const std::vector<std::string>& argv, const fs::path& cwd,
		const std::vector<std::string>& env, int rows, int cols);
	// the user's interactive shell ($SHELL -l on macOS, $SHELL on Linux, %COMSPEC% on Windows)
	static std::vector<std::string> default_shell();

	virtual ~Pty() = default;
	// waits up to timeout_ms for output (called by the reader thread only)
	virtual ReadResult read(char* buffer, size_t size, int timeout_ms) = 0;
	// writes everything unless the pty breaks (called by the writer thread only)
	virtual bool write(std::string_view data) = 0;
	virtual void resize(int rows, int cols) = 0;
	// asks the child to hang up; non-blocking, unblocks a pending read
	virtual void hang_up() = 0;
	// a program other than the first process holds the terminal (a job in the shell's foreground)
	virtual bool busy() const { return false; }
};

} // namespace ed
