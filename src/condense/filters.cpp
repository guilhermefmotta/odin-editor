// The condenser's filters. Each one drops only the lines it knows to be noise and keeps the rest, so a
// message it has never seen (a new error, another tool's output) reaches the model as it was.
#include "condense/filters.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <format>
#include <set>

namespace ed::condense::detail {

// ---- helpers ----

bool starts_with(std::string_view s, std::string_view p) { return s.substr(0, p.size()) == p; }
bool contains(std::string_view s, std::string_view p) { return s.find(p) != std::string_view::npos; }

bool icontains(std::string_view s, std::string_view p) {
	if (p.empty()) return true;
	if (s.size() < p.size()) return false;
	for (size_t i = 0; i + p.size() <= s.size(); ++i) {
		size_t k = 0;
		while (k < p.size() && std::tolower(static_cast<unsigned char>(s[i + k])) == std::tolower(static_cast<unsigned char>(p[k]))) ++k;
		if (k == p.size()) return true;
	}
	return false;
}

std::string_view trim_left(std::string_view s) {
	size_t i = 0;
	while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
	return s.substr(i);
}

std::string_view trim(std::string_view s) {
	s = trim_left(s);
	while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
	return s;
}

bool has_arg(const std::vector<std::string>& args, std::initializer_list<std::string_view> names) {
	for (const std::string& a : args)
		for (std::string_view n : names) {
			if (a == n) return true;
			if (n.starts_with("--") && a.size() > n.size() && a.starts_with(n) && a[n.size()] == '=') return true;
		}
	return false;
}

bool important(std::string_view line) {
	for (const char* word : { "error", "fail", "warn", "panic", "exception", "fatal", "traceback", "assert", "denied", "abort", "segmentation",
			 "cannot", "could not", "couldn't", "unable to", "not found", "undefined", "timed out", "timeout", "killed", "oom" })
		if (icontains(line, word)) return true;
	return has_file_line(line);
}

bool has_file_line(std::string_view line) {
	// a path with an extension right before ":<digits>" (src/a.cpp:12, C:\x\y.rs:3:7, a.py", line 4 is not)
	for (size_t colon = line.find(':'); colon != std::string_view::npos; colon = line.find(':', colon + 1)) {
		if (colon + 1 >= line.size() || !std::isdigit(static_cast<unsigned char>(line[colon + 1]))) continue;
		size_t i = colon;
		bool dot = false, name = false;
		while (i > 0) {
			const char c = line[i - 1];
			if (c == '.') dot = true;
			else if (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-' || c == '/' || c == '\\') name = true;
			else break;
			--i;
		}
		if (dot && name) return true;
	}
	return icontains(line, "\", line ");
}

void cap(Lines& lines, size_t max, std::string_view what) {
	if (lines.size() <= max) return;
	const size_t more = lines.size() - max;
	lines.resize(max);
	lines.push_back(std::format("... {} more {}", more, what));
}

void cut_long(Lines& lines, size_t max) {
	for (std::string& l : lines) {
		if (l.size() <= max) continue;
		size_t at = max;
		while (at > 0 && (static_cast<unsigned char>(l[at]) & 0xC0) == 0x80) --at; // not inside a UTF-8 character
		const size_t rest = l.size() - at;
		l.resize(at);
		l += std::format(" ... ({} more characters)", rest);
	}
}

void squeeze_blank(Lines& lines) {
	Lines out;
	out.reserve(lines.size());
	for (std::string& l : lines) {
		const bool blank = trim(l).empty();
		if (blank && (out.empty() || trim(out.back()).empty())) continue;
		out.push_back(blank ? std::string() : std::move(l));
	}
	while (!out.empty() && out.back().empty()) out.pop_back();
	lines = std::move(out);
}

void collapse_repeats(Lines& lines) {
	Lines out;
	out.reserve(lines.size());
	for (size_t i = 0; i < lines.size();) {
		size_t j = i + 1;
		while (j < lines.size() && lines[j] == lines[i]) ++j;
		if (j - i > 1 && !trim(lines[i]).empty()) out.push_back(std::format("{} (x{})", lines[i], j - i));
		else out.push_back(std::move(lines[i]));
		i = j;
	}
	lines = std::move(out);
}

void squeeze_spaces(Lines& lines) {
	for (std::string& l : lines) {
		std::string out;
		out.reserve(l.size());
		for (size_t i = 0; i < l.size();) {
			if (l[i] == ' ') {
				size_t j = i;
				while (j < l.size() && l[j] == ' ') ++j;
				out.append(j - i >= 3 ? 2 : j - i, ' ');
				i = j;
			} else {
				out += l[i++];
			}
		}
		l = std::move(out);
	}
}

namespace {

bool all_digits(std::string_view s) {
	return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; });
}

// "  Compiling foo v1" -> true for word "Compiling": the status words cargo, go and others right-align
bool status_word(std::string_view line, std::initializer_list<std::string_view> words) {
	const std::string_view t = trim_left(line);
	for (std::string_view w : words)
		if (starts_with(t, w) && (t.size() == w.size() || t[w.size()] == ' ')) return true;
	return false;
}

// ---- git diff (also git show's and git log -p's) ----

bool lockfile(std::string_view path) {
	for (const char* name : { "package-lock.json", "yarn.lock", "pnpm-lock.yaml", "Cargo.lock", "go.sum", "poetry.lock", "Gemfile.lock", "composer.lock",
			 "Pipfile.lock", "uv.lock", "bun.lockb", "flake.lock" })
		if (path.ends_with(name)) return true;
	return false;
}

// One file's diff at a time: its header (diff --git, mode, rename) kept, index / --- / +++ dropped (the
// diff --git line names both sides), hunks kept with at most 3 context lines on each side of a change,
// at most 400 lines of hunks per file (20 for a lock file).
void diff_lines(const Lines& in, size_t from, size_t to, Lines& out) {
	bool header = false;
	size_t file_budget = 0, file_left_out = 0;
	std::vector<std::string> context; // the context lines since the last change of the hunk
	bool change_seen = false;
	auto flush_context = [&](bool before_change) {
		// after a change: 3 lines kept; before the next one: its 3; what is between is counted
		const size_t n = context.size();
		if (n <= 6 || (!change_seen && !before_change)) {
			for (auto& c : context) out.push_back(std::move(c));
		} else if (!change_seen) { // the hunk's leading context: its last 3
			out.push_back(std::format("  ... {} unchanged lines", n - 3));
			for (size_t i = n - 3; i < n; ++i) out.push_back(std::move(context[i]));
		} else if (!before_change) { // the trailing context: its first 3
			for (size_t i = 0; i < 3; ++i) out.push_back(std::move(context[i]));
			out.push_back(std::format("  ... {} unchanged lines", n - 3));
		} else {
			for (size_t i = 0; i < 3; ++i) out.push_back(std::move(context[i]));
			out.push_back(std::format("  ... {} unchanged lines", n - 6));
			for (size_t i = n - 3; i < n; ++i) out.push_back(std::move(context[i]));
		}
		context.clear();
	};
	auto end_file = [&] {
		flush_context(false);
		if (file_left_out > 0) out.push_back(std::format("... {} more lines of this file's diff", file_left_out));
		file_left_out = 0;
	};
	for (size_t i = from; i < to; ++i) {
		const std::string& l = in[i];
		if (starts_with(l, "diff --git ") || starts_with(l, "diff --cc ") || starts_with(l, "diff --combined ")) {
			end_file();
			header = true;
			change_seen = false;
			const std::string path = l.substr(l.rfind(' ') + 1);
			file_budget = lockfile(path) ? 20 : 400;
			out.push_back(l);
			continue;
		}
		if (header) {
			if (starts_with(l, "@@")) {
				header = false;
			} else {
				if (starts_with(l, "index ") || starts_with(l, "--- ") || starts_with(l, "+++ ")) continue;
				out.push_back(l);
				continue;
			}
		}
		if (file_budget == 0 && !starts_with(l, "diff ")) {
			++file_left_out;
			continue;
		}
		--file_budget;
		if (starts_with(l, "@@")) {
			flush_context(false);
			change_seen = false;
			out.push_back(l);
			continue;
		}
		if (starts_with(l, " ") || l.empty()) {
			context.push_back(l);
			continue;
		}
		if (starts_with(l, "+") || starts_with(l, "-")) {
			flush_context(true);
			change_seen = true;
			out.push_back(l);
			continue;
		}
		flush_context(false);
		out.push_back(l); // "\ No newline at end of file", Binary files ... differ
	}
	end_file();
}

bool summary_only(const std::vector<std::string>& args) {
	return has_arg(args, { "--stat", "--shortstat", "--numstat", "--name-only", "--name-status", "--summary", "--check", "--raw", "--dirstat",
		"--compact-summary", "-s", "--no-patch", "--porcelain", "--word-diff", "--color-words" });
}

// a commit's header in git show / git log form, kept short: "<sha7> <subject>" then its other lines
// indented; "Author: a <e>" and "Date: d" joined on one line
void commit_header(const Lines& in, size_t& i, size_t to, Lines& out) {
	std::string sha = in[i].substr(7), refs;
	if (const size_t sp = sha.find(' '); sp != std::string::npos) {
		refs = sha.substr(sp);
		sha.resize(sp);
	}
	if (sha.size() > 12) sha.resize(12);
	++i;
	std::string author, date, merge;
	Lines body;
	for (; i < to; ++i) {
		const std::string& l = in[i];
		if (starts_with(l, "commit ") || starts_with(l, "diff ")) break;
		if (starts_with(l, "Author: ")) author = std::string(trim(std::string_view(l).substr(8)));
		else if (starts_with(l, "Date: ")) date = std::string(trim(std::string_view(l).substr(6)));
		else if (starts_with(l, "Merge: ")) merge = l.substr(7);
		else if (starts_with(l, "    ")) body.push_back(l.substr(4));
		else if (trim(l).empty()) body.emplace_back();
		else if (starts_with(l, "AuthorDate:") || starts_with(l, "Commit:") || starts_with(l, "CommitDate:")) body.push_back(l);
		else break; // a --stat line, another tool's text: the caller goes on from here
	}
	while (!body.empty() && body.front().empty()) body.erase(body.begin());
	const std::string subject = body.empty() ? std::string() : body.front();
	out.push_back(std::format("{} {}{}", sha, subject, refs));
	std::string by;
	if (!author.empty()) by = "by " + author;
	if (!date.empty()) by += (by.empty() ? "" : ", ") + date;
	if (!merge.empty()) by += (by.empty() ? "merge " : " \xC2\xB7 merge ") + merge;
	if (!by.empty()) out.push_back("  " + by);
	for (size_t k = 1; k < body.size(); ++k)
		if (!body[k].empty()) out.push_back("  " + body[k]);
}

} // namespace

// ---- git ----

Lines git_status(const Input& in, Lines lines) {
	if (has_arg(in.args, { "-s", "--short", "--porcelain", "-z", "--null" }) || has_arg(in.args, { "--porcelain=v1", "--porcelain=v2" })) return lines;
	Lines out;
	size_t section_files = 0, left_out = 0;
	auto end_section = [&] {
		if (left_out > 0) out.push_back(std::format("  ... {} more", left_out));
		section_files = 0;
		left_out = 0;
	};
	for (std::string& l : lines) {
		const std::string_view t = trim(l);
		if (t.empty()) continue;
		// the hints: (use "git add <file>..." to ...), (commit or discard the untracked or modified content in submodules)
		if (t.front() == '(' && t.back() == ')' && (contains(t, "git ") || contains(t, "commit or discard"))) continue;
		if (l[0] == '\t' || starts_with(l, "        ")) {
			if (section_files >= 100) {
				++left_out;
				continue;
			}
			++section_files;
			std::string entry(t);
			// "modified:   a.cpp" -> "modified: a.cpp"
			if (const size_t colon = entry.find(":   "); colon != std::string::npos && colon < 20) {
				size_t j = colon + 1;
				while (j < entry.size() && entry[j] == ' ') ++j;
				entry = entry.substr(0, colon + 1) + " " + entry.substr(j);
			}
			out.push_back("  " + entry);
			continue;
		}
		end_section();
		// "no changes added to commit (use "git add" and/or "git commit -a")": the hint dropped
		std::string line = l;
		if (const size_t hint = line.find(" (use \"git"); hint != std::string::npos && line.back() == ')') line.resize(hint);
		out.push_back(std::move(line));
	}
	end_section();
	return out;
}

Lines git_diff(const Input& in, Lines lines) {
	if (summary_only(in.args)) return lines;
	Lines out;
	size_t first = 0;
	while (first < lines.size() && !starts_with(lines[first], "diff ")) out.push_back(lines[first++]); // a warning before the diff
	diff_lines(lines, first, lines.size(), out);
	return out;
}

Lines git_show(const Input& in, Lines lines) {
	Lines out;
	const bool patch = !summary_only(in.args) && !has_arg(in.args, { "--oneline", "--format", "--pretty" });
	size_t i = 0;
	while (i < lines.size()) {
		if (starts_with(lines[i], "commit ")) {
			commit_header(lines, i, lines.size(), out);
			continue;
		}
		if (starts_with(lines[i], "diff ") && patch) {
			size_t end = i + 1;
			while (end < lines.size() && !starts_with(lines[end], "commit ")) ++end;
			diff_lines(lines, i, end, out);
			i = end;
			continue;
		}
		out.push_back(std::move(lines[i++])); // a blob (git show HEAD:file), a tag, --stat lines
	}
	return out;
}

Lines git_log(const Input& in, Lines lines) {
	// a format of the user's own: as it is (the commits capped)
	const bool custom = has_arg(in.args, { "--oneline", "--format", "--pretty", "--graph", "--raw", "-L" });
	const bool patch = has_arg(in.args, { "-p", "-u", "--patch", "-U" }) || std::any_of(in.args.begin(), in.args.end(), [](const std::string& a) { return starts_with(a, "-U"); });
	if (custom) {
		if (!patch) cap(lines, 400, "lines (commits left out)");
		return lines;
	}
	Lines out;
	size_t commits = 0, left_out = 0;
	for (size_t i = 0; i < lines.size();) {
		if (starts_with(lines[i], "commit ")) {
			if (++commits > 100) {
				++left_out;
				++i;
				while (i < lines.size() && !starts_with(lines[i], "commit ")) ++i;
				continue;
			}
			commit_header(lines, i, lines.size(), out);
			continue;
		}
		if (commits > 100) {
			++i;
			continue;
		}
		if (starts_with(lines[i], "diff ")) {
			size_t end = i + 1;
			while (end < lines.size() && !starts_with(lines[end], "commit ")) ++end;
			diff_lines(lines, i, end, out);
			i = end;
			continue;
		}
		out.push_back(std::move(lines[i++]));
	}
	if (left_out > 0) out.push_back(std::format("... {} more commits", left_out));
	return out;
}

// ---- cargo ----

Lines cargo(const Input&, Lines lines) {
	Lines out;
	for (size_t i = 0; i < lines.size(); ++i) {
		std::string& l = lines[i];
		if (status_word(l, { "Compiling", "Checking", "Building", "Downloaded", "Downloading", "Updating", "Fresh", "Blocking", "Locking", "Adding", "Documenting",
				"Unpacking", "Packaging", "Verifying", "Archiving", "Removing", "Installing", "Installed", "Replacing", "Replaced" }))
			continue;
		if (status_word(l, { "Running" }) && (contains(l, "unittests") || contains(l, "tests/") || contains(l, "tests\\") || contains(l, "benches")))
			continue;
		if (status_word(l, { "Doc-tests" })) continue;
		if (starts_with(l, "test ") && (l.ends_with(" ... ok") || l.ends_with(" ... ignored") || contains(l, " ... ignored, "))) continue;
		if (starts_with(l, "running ") && l.ends_with(" tests") ) continue;
		if (starts_with(l, "running 1 test")) continue;
		// an empty test binary: "test result: ok. 0 passed; 0 failed; ..."
		if (starts_with(l, "test result: ok. 0 passed; 0 failed")) continue;
		out.push_back(std::move(l));
	}
	return out;
}

// ---- go ----

Lines go(const Input&, Lines lines) {
	Lines out, pending; // pending: a running test's output (dropped when it passes)
	for (std::string& l : lines) {
		const std::string_view t = trim_left(l);
		if (starts_with(t, "=== RUN") || starts_with(t, "=== PAUSE") || starts_with(t, "=== CONT") || starts_with(t, "=== NAME")) continue;
		if (starts_with(l, "go: downloading ") || starts_with(l, "go: finding ") || starts_with(l, "go: extracting ")) continue;
		if (starts_with(l, "?   \t") && l.ends_with("[no test files]")) continue;
		if (starts_with(t, "--- PASS: ") || starts_with(t, "--- SKIP: ")) {
			for (std::string& p : pending)
				if (important(p) && !has_file_line(p)) out.push_back(std::move(p)); // a panic recovered, a warning
			pending.clear();
			continue;
		}
		if (starts_with(t, "--- FAIL: ")) {
			for (std::string& p : pending) out.push_back(std::move(p));
			pending.clear();
			out.push_back(std::move(l));
			continue;
		}
		if (l == "PASS") continue;
		if (starts_with(l, "ok  \t") || starts_with(l, "FAIL\t") || l == "FAIL" || starts_with(l, "# ")) {
			for (std::string& p : pending) out.push_back(std::move(p));
			pending.clear();
			out.push_back(std::move(l));
			continue;
		}
		pending.push_back(std::move(l));
	}
	for (std::string& p : pending) out.push_back(std::move(p));
	return out;
}

// ---- npm / pnpm / yarn ----

namespace {
bool spinner(std::string_view t) {
	for (const char* s : { "\xE2\xA0\x8B", "\xE2\xA0\x99", "\xE2\xA0\xB9", "\xE2\xA0\xB8", "\xE2\xA0\xBC", "\xE2\xA0\xB4", "\xE2\xA0\xA6", "\xE2\xA0\xA7", "\xE2\xA0\x87",
			 "\xE2\xA0\x8F", "\xE2\xA0\xBF", "\xE2\xB8\xA8" }) // braille spinners, the npm progress bar's bracket
		if (starts_with(t, s)) return true;
	return false;
}
// "[2/4] Fetching packages..." (yarn 1)
bool step_line(std::string_view t) {
	if (t.size() < 6 || t[0] != '[') return false;
	const size_t slash = t.find('/'), close = t.find(']');
	return slash != std::string_view::npos && close != std::string_view::npos && slash < close && all_digits(t.substr(1, slash - 1)) &&
		all_digits(t.substr(slash + 1, close - slash - 1));
}
bool js_noise(std::string_view l) {
	const std::string_view t = trim_left(l);
	if (spinner(t)) return true;
	for (const char* p : { "npm http ", "npm timing ", "npm sill ", "npm verb ", "npm notice", "npm info ", "Progress: resolved ", "Downloading registry" })
		if (starts_with(t, p)) return true;
	if (step_line(t)) return true;
	if (!t.empty() && std::all_of(t.begin(), t.end(), [](char c) { return c == '+' || c == '-'; }) && t.size() > 3) return true; // pnpm's bar
	if (starts_with(t, "info ") && !important(t)) return true; // yarn 1
	if (starts_with(t, "\xE2\x9E\xA4 YN0000: ") && !important(t)) return true; // yarn berry's steps (YN0000); its warnings have other codes
	if (contains(t, "packages are looking for funding") || contains(t, "package is looking for funding") || starts_with(t, "run `npm fund`")) return true;
	return false;
}
} // namespace

Lines js_install(const Input&, Lines lines) {
	Lines out;
	for (std::string& l : lines)
		if (!js_noise(l)) out.push_back(std::move(l));
	return out;
}

Lines js_script(const Input& in, Lines lines) {
	Lines kept;
	for (size_t i = 0; i < lines.size(); ++i) {
		const std::string& l = lines[i];
		// "> odin@1.2.0 test" (the script's name) before "> jest" (what it runs): the first dropped
		if (starts_with(l, "> ") && contains(l, "@") && i + 1 < lines.size() && starts_with(lines[i + 1], "> ")) continue;
		if (js_noise(l)) continue;
		kept.push_back(l);
	}
	// what the script ran, by what it printed
	bool js = false, py = false, rust = false, gol = false, make = false;
	for (const std::string& l : kept) {
		if (starts_with(l, "Test Suites:") || starts_with(trim_left(l), "Test Files ") || starts_with(l, "PASS ") || starts_with(l, "FAIL ")) js = true;
		if (contains(l, "test session starts")) py = true;
		if (status_word(l, { "Compiling" }) || starts_with(l, "test result: ")) rust = true;
		if (starts_with(l, "ok  \t") || starts_with(l, "--- FAIL: ")) gol = true;
		if (starts_with(l, "[") && (contains(l, "%] Building") || contains(l, "%] Linking"))) make = true;
	}
	if (js) return js_test(in, std::move(kept));
	if (py) return pytest(in, std::move(kept));
	if (rust) return cargo(in, std::move(kept));
	if (gol) return go(in, std::move(kept));
	if (make) return build(in, std::move(kept));
	return kept;
}

// ---- jest / vitest ----

Lines js_test(const Input&, Lines lines) {
	Lines out;
	bool in_pass = false; // the lines of a passing file (jest's verbose tree, its console output)
	size_t passed_files = 0;
	for (std::string& l : lines) {
		const std::string_view t = trim_left(l);
		if (starts_with(l, "PASS ")) {
			in_pass = true;
			++passed_files;
			continue;
		}
		if (in_pass) {
			if (t.empty() || l[0] == ' ') continue;
			in_pass = false;
		}
		if (starts_with(l, "RUNS ") || starts_with(l, "Determining test suites to run")) continue;
		// a passing / skipped test or file: jest (checkmark, the Windows square root, circle), vitest (checkmark, down arrow)
		if (starts_with(t, "\xE2\x9C\x93") || starts_with(t, "\xE2\x88\x9A") || starts_with(t, "\xE2\x97\x8B") || starts_with(t, "\xE2\x86\x93")) continue;
		if (starts_with(trim(l), "RUN  v")) continue; // vitest's banner
		out.push_back(std::move(l));
	}
	(void)passed_files;
	return out;
}

// ---- pytest ----

Lines pytest(const Input&, Lines lines) {
	Lines out;
	for (std::string& l : lines) {
		const std::string_view t = trim(l);
		if (starts_with(t, "platform ") || starts_with(t, "cachedir:") || starts_with(t, "rootdir:") || starts_with(t, "plugins:") ||
			starts_with(t, "configfile:") || starts_with(t, "testpaths:") || starts_with(t, "cacheprovider") || starts_with(t, "collecting ") ||
			starts_with(t, "-- Docs: https://docs.pytest.org"))
			continue;
		if (starts_with(t, "=") && contains(t, " test session starts ")) continue;
		// verbose: "tests/test_a.py::test_x PASSED   [ 10%]"
		if (contains(t, "::")) {
			std::string_view s = t;
			if (s.ends_with("]") && s.rfind(" [") != std::string_view::npos) s = trim(s.substr(0, s.rfind(" [")));
			if (s.ends_with(" PASSED") || s.ends_with(" SKIPPED") || s.ends_with(" XFAIL") || contains(s, " SKIPPED (") || contains(s, " XFAIL ("))
				continue;
		}
		// "tests/test_a.py ..F.s   [ 40%]": only a file with a failure or an error stays
		if (const size_t sp = t.find(' '); sp != std::string_view::npos && (t.substr(0, sp).ends_with(".py"))) {
			std::string_view marks = trim(t.substr(sp));
			if (const size_t br = marks.rfind('['); br != std::string_view::npos && marks.ends_with("%]")) marks = trim(marks.substr(0, br));
			if (!marks.empty() && std::all_of(marks.begin(), marks.end(), [](char c) { return c == '.' || c == 's' || c == 'x' || c == 'X'; })) continue;
			if (!marks.empty() && std::all_of(marks.begin(), marks.end(), [](char c) { return std::strchr(".sxXFE", c) != nullptr; })) {
				out.push_back(std::string(t.substr(0, sp)) + " " + std::string(marks));
				continue;
			}
		}
		// a progress line alone ("....  [ 50%]"): a long file's marks wrapped
		if (!t.empty() && t.ends_with("%]")) {
			std::string_view marks = trim(t.substr(0, t.rfind('[')));
			if (!marks.empty() && std::all_of(marks.begin(), marks.end(), [](char c) { return c == '.' || c == 's' || c == 'x' || c == 'X'; })) continue;
		}
		out.push_back(std::move(l));
	}
	return out;
}

// ---- make / cmake / ninja ----

Lines build(const Input&, Lines lines) {
	Lines out;
	std::set<std::string> warnings_seen;
	size_t repeated = 0;
	bool skipping = false; // the source lines under a repeated warning
	for (std::string& l : lines) {
		const std::string_view t = trim_left(l);
		if (skipping) {
			if (!l.empty() && (l[0] == ' ' || l[0] == '\t' || starts_with(t, "|") || (std::isdigit(static_cast<unsigned char>(t.empty() ? 'x' : t[0])) && contains(t, " |"))))
				continue;
			skipping = false;
		}
		// ninja "[12/340] Building CXX object ...", CMake's makefiles "[ 42%] Building ..."
		if (starts_with(l, "[")) {
			const size_t close = l.find(']');
			if (close != std::string::npos) {
				std::string_view inside = trim(std::string_view(l).substr(1, close - 1));
				const bool percent = inside.ends_with("%") && all_digits(trim(inside.substr(0, inside.size() - 1)));
				const size_t slash = inside.find('/');
				const bool count = slash != std::string_view::npos && all_digits(inside.substr(0, slash)) && all_digits(inside.substr(slash + 1));
				if ((percent || count) && !important(std::string_view(l).substr(close + 1))) continue;
			}
		}
		if ((starts_with(l, "make") || starts_with(l, "gmake") || starts_with(l, "mingw32-make")) && (contains(l, ": Entering directory") || contains(l, ": Leaving directory")))
			continue;
		if (starts_with(l, "Scanning dependencies of target ") || starts_with(l, "Consolidate compiler generated dependencies of target ")) continue;
		if (starts_with(l, "-- ")) {
			bool noise = false;
			for (const char* p : { "-- The C compiler identification", "-- The CXX compiler identification", "-- The ASM compiler identification",
					 "-- The OBJC compiler identification", "-- The OBJCXX compiler identification", "-- Detecting ", "-- Check for working ",
					 "-- Looking for ", "-- Performing Test ", "-- Check if compiler accepts", "-- Checking whether", "-- Check size of ",
					 "-- Check if the system is big endian", "-- Searching 16 bit integer", "-- Checking for module" })
				if (starts_with(l, p) && !important(std::string_view(l).substr(3))) noise = true;
			// a check that did not find something stays (" - not found" / " - Failed" are words important() knows)
			if (noise) continue;
		}
		// the same warning again (a header included by many files): once, then counted
		if (contains(l, ": warning: ") || contains(l, ": warning C") || contains(l, ") : warning ")) {
			if (!warnings_seen.insert(l).second) {
				++repeated;
				skipping = true;
				continue;
			}
		}
		out.push_back(std::move(l));
	}
	if (repeated > 0) out.push_back(std::format("({} repeated warning{} left out)", repeated, repeated == 1 ? "" : "s"));
	return out;
}

Lines ctest(const Input&, Lines lines) {
	Lines out;
	for (std::string& l : lines) {
		const std::string_view t = trim_left(l);
		// "      Start  1: unit_core", "  1/50 Test  #1: unit_core ........   Passed    0.12 sec"
		if (starts_with(t, "Start ") && contains(t, ": ")) continue;
		if (contains(l, " Test ") && contains(l, "#") && contains(l, " Passed ") && contains(l, " sec")) continue;
		if (starts_with(t, "UpdateCTestConfiguration") || starts_with(t, "Parse Config file") || starts_with(t, "Constructing a list of tests") ||
			starts_with(t, "Updating test list for fixtures") || starts_with(t, "Added ") || starts_with(t, "Checking test dependency graph") ||
			starts_with(t, "Checking test dependency graph end"))
			continue;
		out.push_back(std::move(l));
	}
	return out;
}

// ---- ls / find / tree ----

namespace {
std::string human_size(std::string_view bytes) {
	if (!all_digits(bytes)) return std::string(bytes);
	double n = std::stod(std::string(bytes));
	if (n < 1024) return std::string(bytes);
	const char* units[] = { "K", "M", "G", "T" };
	int u = -1;
	while (n >= 1024 && u < 3) {
		n /= 1024;
		++u;
	}
	return n >= 10 ? std::format("{:.0f}{}", n, units[u]) : std::format("{:.1f}{}", n, units[u]);
}

// "drwxr-xr-x  5 ana staff  160 Jan  1 10:00 src" -> "src/"; "-rw-r--r--  1 ana staff 4096 ... a.txt" -> "a.txt  4.0K"
bool ls_long(std::string_view l, std::string& out) {
	if (l.size() < 11 || std::strchr("-dlcbps", l[0]) == nullptr) return false;
	for (size_t i = 1; i < 10; ++i)
		if (std::strchr("rwxsStT-", l[i]) == nullptr) return false;
	// mode links owner group size month day time|year name...
	size_t at = 0;
	int field = 0;
	std::string_view size;
	while (at < l.size() && field < 8) {
		while (at < l.size() && l[at] == ' ') ++at;
		size_t end = at;
		while (end < l.size() && l[end] != ' ') ++end;
		const std::string_view w = l.substr(at, end - at);
		if (field == 4) size = w;
		// devices: "8, 1" (major, minor): one field more
		if (field == 4 && w.ends_with(",")) --field;
		at = end;
		++field;
	}
	while (at < l.size() && l[at] == ' ') ++at;
	if (at >= l.size()) return false;
	std::string name(l.substr(at));
	if (name == "." || name == "..") {
		out.clear();
		return true;
	}
	if (l[0] == 'd') out = name + "/";
	else if (l[0] == 'l') out = name; // "a -> b"
	else {
		out = name + (l[3] == 'x' || l[3] == 's' ? "*" : "") + "  " + human_size(size);
	}
	return true;
}
} // namespace

Lines ls(const Input&, Lines lines) {
	Lines out;
	for (std::string& l : lines) {
		if (starts_with(l, "total ") && all_digits(trim(std::string_view(l).substr(6)))) continue;
		std::string compact;
		if (ls_long(l, compact)) {
			if (!compact.empty()) out.push_back(std::move(compact));
			continue;
		}
		out.push_back(std::move(l));
	}
	cap(out, 300, "entries");
	return out;
}

Lines find(const Input&, Lines lines) {
	Lines out, errors;
	for (std::string& l : lines) {
		if (starts_with(l, "find: ")) errors.push_back(std::move(l));
		else out.push_back(std::move(l));
	}
	cap(out, 300, "paths");
	// errors last, the same kind counted once ("Permission denied" on 400 folders)
	size_t denied = 0;
	Lines kept_errors;
	for (std::string& e : errors) {
		if (e.ends_with(": Permission denied") && ++denied > 5) continue;
		kept_errors.push_back(std::move(e));
	}
	for (std::string& e : kept_errors) out.push_back(std::move(e));
	if (denied > 5) out.push_back(std::format("find: ... {} more folders: Permission denied", denied - 5));
	return out;
}

Lines tree(const Input&, Lines lines) {
	std::string summary;
	if (!lines.empty() && (contains(lines.back(), " director") && contains(lines.back(), " file"))) {
		summary = lines.back();
		lines.pop_back();
	}
	cap(lines, 300, "entries");
	if (!summary.empty()) lines.push_back(std::move(summary));
	return lines;
}

// ---- grep / rg ----

namespace {
// what grep / rg look for: the first argument that is not an option (or -e's)
std::string grep_pattern(const std::vector<std::string>& args) {
	for (size_t i = 0; i < args.size(); ++i) {
		const std::string& a = args[i];
		if (a == "-e" || a == "--regexp") return i + 1 < args.size() ? args[i + 1] : std::string();
		if (a.starts_with("--regexp=")) return a.substr(9);
		if (a == "--") return i + 1 < args.size() ? args[i + 1] : std::string();
		if (a.starts_with("-")) {
			// the options whose value is the next argument
			if (a == "-A" || a == "-B" || a == "-C" || a == "-m" || a == "-g" || a == "-t" || a == "-T" || a == "--glob" || a == "--type" ||
				a == "-f" || a == "--max-count" || a == "--include" || a == "--exclude" || a == "-j" || a == "--threads")
				++i;
			continue;
		}
		return a;
	}
	return {};
}
// a match in a very long line (minified code): "path:1:" and the part around what was looked for
void cut_around(std::string& line, std::string_view pattern, size_t max) {
	if (line.size() <= max) return;
	std::string_view literal = pattern;
	// the longest run of plain characters of a regular expression ("foo\.bar" -> "foo")
	size_t best = 0, best_len = 0;
	for (size_t i = 0; i < pattern.size();) {
		size_t j = i;
		while (j < pattern.size() && (std::isalnum(static_cast<unsigned char>(pattern[j])) || pattern[j] == '_')) ++j;
		if (j - i > best_len) {
			best = i;
			best_len = j - i;
		}
		i = j + 1;
	}
	literal = pattern.substr(best, best_len);
	const size_t prefix = std::min<size_t>(line.find(':', line.find(':') + 1) + 1, 200);
	size_t at = literal.empty() ? std::string::npos : std::string::npos;
	for (size_t i = prefix; !literal.empty() && i + literal.size() <= line.size(); ++i)
		if (icontains(std::string_view(line).substr(i, literal.size()), literal)) {
			at = i;
			break;
		}
	if (at == std::string::npos) return; // cut_long does it
	size_t from = at > 100 ? at - 100 : prefix;
	if (from < prefix) from = prefix;
	size_t to = std::min(line.size(), at + literal.size() + 100);
	while (from > prefix && (static_cast<unsigned char>(line[from]) & 0xC0) == 0x80) --from;
	while (to < line.size() && (static_cast<unsigned char>(line[to]) & 0xC0) == 0x80) ++to;
	std::string out = line.substr(0, prefix);
	if (from > prefix) out += std::format("... ({} characters) ", from - prefix);
	out += line.substr(from, to - from);
	if (to < line.size()) out += std::format(" ... ({} more characters)", line.size() - to);
	line = std::move(out);
}
} // namespace

Lines grep(const Input& in, Lines lines) {
	const std::string pattern = grep_pattern(in.args);
	// "path:12:text" / "path:text" / "path-12-context": at most 30 lines per file, 300 in all
	Lines out;
	std::string file;
	size_t in_file = 0, file_left = 0;
	auto end_file = [&] {
		if (file_left > 0) out.push_back(std::format("... {} more matches in {}", file_left, file));
		file_left = 0;
		in_file = 0;
	};
	for (std::string& l : lines) {
		std::string name;
		if (const size_t colon = l.find(':'); colon != std::string::npos && colon > 0) {
			name = l.substr(0, colon);
			// C:\path on Windows: the drive's colon is not the separator
			if (name.size() == 1 && colon + 1 < l.size() && (l[colon + 1] == '\\' || l[colon + 1] == '/')) {
				const size_t next = l.find(':', colon + 1);
				name = next == std::string::npos ? std::string() : l.substr(0, next);
			}
		}
		if (name.empty() || name.find(' ') != std::string::npos) { // no file prefix (grep on stdin, one file)
			out.push_back(std::move(l));
			continue;
		}
		if (name != file) {
			end_file();
			file = name;
		}
		if (++in_file > 30) {
			++file_left;
			continue;
		}
		out.push_back(std::move(l));
	}
	end_file();
	for (std::string& l : out) cut_around(l, pattern, 300); // a minified file's match
	cut_long(out, 400);
	cap(out, 300, "lines of matches");
	return out;
}

// ---- docker / kubectl ----

namespace {
// docker pull / push: "3f4ca61aafcd: Downloading [==>   ]", one line per layer and state
bool layer_state(std::string_view l) {
	if (l.size() <= 14 || l[12] != ':' || !std::all_of(l.begin(), l.begin() + 12, [](char c) { return std::isxdigit(static_cast<unsigned char>(c)) != 0; }))
		return false;
	const std::string_view state = trim(l.substr(13));
	for (const char* s : { "Pulling fs layer", "Waiting", "Downloading", "Verifying Checksum", "Download complete", "Extracting", "Pull complete",
			 "Already exists", "Pushing", "Pushed", "Preparing", "Layer already exists", "Mounted from", "Retrying" })
		if (starts_with(state, s)) return true;
	return false;
}
// docker compose: " Container app-db-1  Starting" before its "Started": the states on the way dropped
bool compose_transition(std::string_view t) {
	bool object = false;
	for (const char* o : { "Container ", "Network ", "Volume ", "Image " })
		if (starts_with(t, o)) object = true;
	if (!object) return false;
	const std::string_view s = trim(t);
	const size_t sp = s.rfind(' ');
	// "Running": its state (already up), not a step
	return sp != std::string_view::npos && s.substr(sp + 1).ends_with("ing") && s.substr(sp + 1) != "Running" && !important(s);
}
} // namespace

Lines docker(const Input& in, Lines lines) {
	if (in.sub == "ps" || in.sub == "images" || in.sub == "ls" || in.sub == "top") {
		squeeze_spaces(lines);
		return lines;
	}
	Lines out;
	std::string running; // docker compose's "[+] Running 3/3": only its last state
	for (std::string& l : lines) {
		const std::string_view t = trim_left(l);
		if (t.empty()) continue;
		if (spinner(t)) continue;
		if (starts_with(t, "[+] ")) {
			running = l;
			continue;
		}
		if (layer_state(l) || compose_transition(t)) continue;
		// BuildKit's plain progress: "#5 [2/6] RUN npm ci" kept, its bookkeeping and (on success) its output dropped
		if (l.size() > 1 && l[0] == '#' && std::isdigit(static_cast<unsigned char>(l[1]))) {
			const size_t sp = l.find(' ');
			const std::string_view rest = sp == std::string::npos ? std::string_view() : std::string_view(l).substr(sp + 1);
			if (starts_with(rest, "[") && !starts_with(rest, "[internal]")) {
				out.push_back(std::string(rest));
				continue;
			}
			if (starts_with(rest, "ERROR") || starts_with(rest, "naming to") || starts_with(rest, "writing image") || starts_with(rest, "exporting to image")) {
				out.push_back(std::string(rest));
				continue;
			}
			if (starts_with(rest, "DONE") || starts_with(rest, "CACHED") || starts_with(rest, "[internal]") || starts_with(rest, "sha256:") ||
				starts_with(rest, "transferring") || starts_with(rest, "resolve ") || starts_with(rest, "extracting ") || starts_with(rest, "load ") ||
				starts_with(rest, "exporting ") || starts_with(rest, "writing ") || starts_with(rest, "unpacking ") || starts_with(rest, "preparing ") ||
				starts_with(rest, "... "))
				continue;
			// "#7 0.512 npm warn ..." (a step's output): kept when the build failed or it is a problem
			if (in.exit_code != 0 || important(rest)) out.push_back(std::string(rest));
			continue;
		}
		// the classic builder
		if (starts_with(t, "---> Running in ") || starts_with(t, "---> ") || starts_with(l, "Removing intermediate container ") ||
			starts_with(l, "Sending build context to Docker daemon"))
			continue;
		out.push_back(std::move(l));
	}
	if (!running.empty()) out.insert(out.begin(), std::move(running));
	return out;
}

Lines kubectl(const Input& in, Lines lines) {
	if (in.sub == "get" || in.sub == "top" || in.sub == "events") {
		squeeze_spaces(lines);
		return lines;
	}
	if (in.sub == "describe") {
		Lines out;
		for (size_t i = 0; i < lines.size(); ++i) {
			std::string& l = lines[i];
			// the last applied configuration: a whole object as one line of JSON
			if (contains(l, "kubectl.kubernetes.io/last-applied-configuration")) {
				if (i + 1 < lines.size() && starts_with(trim_left(lines[i + 1]), "{")) ++i;
				continue;
			}
			out.push_back(std::move(l));
		}
		squeeze_spaces(out);
		return out;
	}
	return lines;
}

Lines logs(const Input&, Lines lines) {
	if (lines.size() <= 400) return lines;
	// the head's problems, then the last 200 lines as they were
	Lines out;
	const size_t tail = lines.size() - 200;
	size_t left_out = 0;
	for (size_t i = 0; i < tail; ++i) {
		if (important(lines[i])) out.push_back(std::move(lines[i]));
		else ++left_out;
	}
	out.push_back(std::format("... {} earlier log lines left out (the errors and warnings among them kept above)", left_out));
	for (size_t i = tail; i < lines.size(); ++i) out.push_back(std::move(lines[i]));
	return out;
}

} // namespace ed::condense::detail
