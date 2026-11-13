// Unified diffs as data (no UI): parsing `git diff` output into lines with
// their numbers and hunks, and building the partial patches that stage,
// unstage or discard a hunk or some of its lines (`git apply [--cached] [-R]`).
#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace ed::diffmodel {

enum class LineKind { Header, Hunk, Context, Added, Removed, NoNewline };

struct Line {
	std::string text; // as in the diff, sign included
	LineKind kind = LineKind::Header;
	int old_no = 0, new_no = 0; // 1-based, 0 when the side has no such line
	int hunk = -1;
};

struct Hunk {
	int header = 0;          // index of the "@@" line
	int last = 0;            // index of its last line
	int old_start = 0, new_start = 0;
	int file_header = 0;     // index in Diff::file_headers
};

struct Diff {
	std::vector<Line> lines;
	std::vector<Hunk> hunks;
	std::vector<std::string> file_headers; // "diff --git" up to the first "@@" of each file
	int added = 0, removed = 0;
};

Diff parse(std::string_view text);

// The hunk a line belongs to (a header line belongs to the hunk after it), -1 if none.
int hunk_at(const Diff& diff, int line);

// The patch for lines [from, to] (inclusive) of the diff; with `whole_hunk`,
// the hunk under `from` instead. `reverse`: it will be applied with -R
// (unstage from a --cached diff, discard from a working tree diff).
// Empty when the range holds no change.
std::string build_patch(const Diff& diff, int from, int to, bool reverse, bool whole_hunk);

// Bytes of `a` and `b` that differ, after their common start and end (for
// emphasizing the changed words of a removed / added pair). False when the
// lines are equal or share nothing.
bool changed_span(std::string_view a, std::string_view b, int& a_from, int& a_to, int& b_from, int& b_to);

} // namespace ed::diffmodel
