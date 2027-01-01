// Odin's output condenser (docs/plans/native-intelligence.md, N5; the idea from RTK, Apache-2.0,
// re-implemented): a command's output made shorter before it reaches the model, keeping every error,
// failure, warning, file:line and summary line and dropping what only costs tokens (progress bars,
// ANSI codes, repeated lines, passing tests, download / compile chatter).
//
// One pure filter per tool (git status / diff / log / show, cargo, go, npm / pnpm / yarn, pytest,
// jest / vitest, make / cmake / ninja, ls / find / tree, grep / rg, docker / docker compose, kubectl).
// A filter drops only lines it knows to be noise: whatever it does not recognize is kept. A command
// with no filter passes through byte for byte.
//
// No UI, no process: unit-tested on golden files (tests/unit_condense.cpp, tests/fixtures/condense/).
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace ed::condense {

struct Stats {
	std::string filter; // the filter that ran ("git-status", ...; "" none: passed through)
	size_t bytes_in = 0, bytes_out = 0;
	size_t lines_in = 0, lines_out = 0;
	int64_t tokens_saved = 0; // estimate_tokens(in) - estimate_tokens(out), never below 0
	// the condensed text left lines out (the full output is then worth keeping)
	bool dropped() const { return lines_out < lines_in || bytes_out < bytes_in; }
};

// `argv`: the command as run (argv[0] the program, a path or a name); `output`: its stdout and stderr,
// merged as they came. Returns the text to show; fills `stats`.
std::string condense(const std::vector<std::string>& argv, std::string_view output, int exit_code, Stats& stats);

// the filter that condenses this command ("" none): a pure look at the program and its arguments
std::string filter_of(const std::vector<std::string>& argv);
inline bool has_filter(const std::vector<std::string>& argv) { return !filter_of(argv).empty(); }

// the program's name as the filters know it: no folder, no .exe / .cmd / .bat, lower case
std::string program_name(std::string_view argv0);

// about 4 bytes per token (the usual estimate for code and logs)
int64_t estimate_tokens(std::string_view text);
size_t count_lines(std::string_view text);

// ANSI escapes (CSI, OSC, single-character ones) removed; a line redrawn with \r (a progress bar) keeps
// only what was drawn last; \r\n is a line end
std::string clean(std::string_view text);

} // namespace ed::condense
