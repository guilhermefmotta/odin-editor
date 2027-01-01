// `odin-editor --condense -- <cmd...>`: runs a command as it is (the same environment, folder and stdin),
// prints its output condensed (condense.hpp) and exits with its exit code. When lines were left out the
// full output is kept in <config>/condense/<id>.log (the last 200 kept) and one line says where; every
// condensed command adds a line to <config>/usage/condense.jsonl, which Token Usage sums up.
#pragma once

#include "condense/condense.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace ed::condense {

namespace fs = std::filesystem;

struct RunResult {
	bool started = false;
	int exit_code = -1;
	std::string output; // stdout and stderr, merged as they came
};

// Runs `argv` (argv[0] looked up in PATH; Windows: PATHEXT and .cmd / .bat through cmd, as Process does) in
// the current folder with the current environment. `pass_stdin`: what this process reads on stdin goes to it
// (its end too); else its stdin is closed at once.
RunResult run_command(const std::vector<std::string>& argv, bool pass_stdin);

fs::path log_dir();    // <config>/condense
fs::path stats_file(); // <config>/usage/condense.jsonl

// The full output as <dir>/<id>.log (the command on its first line); the oldest logs beyond `keep` removed.
// Returns the file's path ("" when it cannot be written).
fs::path save_log(const fs::path& dir, const std::vector<std::string>& argv, std::string_view output, size_t keep = 200);

// one condensed command, as a line of condense.jsonl
struct Record {
	int64_t t = 0;
	std::string command; // the program and its sub-command ("git status", "cargo test")
	std::string cwd;
	Stats stats;
	int exit_code = 0;
};
std::string record_line(const Record& r);
// appends it (the file halved when it grows over 4 MB)
void append_record(const fs::path& file, const Record& r);

// what was saved by condensing in [since, until)
struct Saved {
	int64_t tokens = 0;
	int64_t commands = 0;
	int64_t bytes_in = 0, bytes_out = 0;
};
Saved read_saved(const fs::path& file, int64_t since, int64_t until);

// the entry: `args` are what follows `--condense` (a leading `--` skipped). Returns the exit code.
int run_main(const std::vector<std::string>& args);

} // namespace ed::condense
