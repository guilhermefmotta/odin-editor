#include "condense/condense.hpp"
#include "condense/filters.hpp"

#include <algorithm>
#include <cctype>

namespace ed::condense {

using namespace detail;

namespace {

std::string lower(std::string_view s) {
	std::string out(s);
	for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	return out;
}

bool any_of(std::string_view s, std::initializer_list<std::string_view> list) {
	return std::find(list.begin(), list.end(), s) != list.end();
}

// a package script worth condensing: tests, builds, linters, type checks; never a watcher or a server
bool script_condensable(std::string_view name) {
	const std::string n = lower(name);
	for (const char* no : { "watch", "dev", "serve", "start", "preview" })
		if (n.find(no) != std::string::npos) return false;
	for (const char* yes : { "test", "build", "lint", "check", "typecheck", "type-check", "tsc", "compile", "ci" })
		if (n.starts_with(yes)) return true;
	return false;
}

// a watcher never ends: its output would only show when it is stopped
bool watching(const std::vector<std::string>& args) { return has_arg(args, { "--watch", "--watchAll", "--watch-all" }); }
bool following(const std::vector<std::string>& args) { return has_arg(args, { "-f", "--follow" }); }

struct Resolved {
	std::string filter;
	Input input;
};

// the first argument from `i` on that is not an option (cargo +nightly -q test: test)
size_t first_word(const std::vector<std::string>& a, size_t i) {
	while (i < a.size() && (a[i].starts_with("-") || a[i].starts_with("+"))) ++i;
	return i;
}

Resolved resolve(const std::vector<std::string>& argv) {
	Resolved r;
	if (argv.empty()) return r;
	std::vector<std::string> a = argv;
	a[0] = program_name(argv[0]);
	const std::string& p = a[0];
	auto with = [&](std::string filter, size_t sub_at) {
		r.filter = std::move(filter);
		r.input.argv = a;
		if (sub_at < a.size()) {
			r.input.sub = a[sub_at];
			r.input.args.assign(a.begin() + static_cast<std::ptrdiff_t>(sub_at) + 1, a.end());
		}
		return r;
	};
	auto plain = [&](std::string filter) {
		r.filter = std::move(filter);
		r.input.argv = a;
		r.input.args.assign(a.begin() + 1, a.end());
		return r;
	};

	if (p == "git") {
		size_t i = 1;
		while (i < a.size() && a[i].starts_with("-")) {
			// the options that take a value in the next argument
			if (a[i] == "-C" || a[i] == "-c" || a[i] == "--git-dir" || a[i] == "--work-tree" || a[i] == "--namespace") ++i;
			++i;
		}
		if (i >= a.size()) return r;
		const std::string& s = a[i];
		if (s == "status") return with("git-status", i);
		if (s == "diff") return with("git-diff", i);
		if (s == "show") return with("git-show", i);
		if (s == "log") return with("git-log", i);
		return r;
	}
	if (p == "cargo") {
		const size_t i = first_word(a, 1);
		if (i < a.size() && any_of(a[i], { "build", "b", "check", "c", "test", "t", "clippy", "doc", "bench", "fetch", "update" })) return with("cargo", i);
		return r;
	}
	if (p == "go") {
		if (a.size() > 1 && any_of(a[1], { "build", "test", "vet", "install", "generate" }) && !watching(a)) return with("go", 1);
		return r;
	}
	if (p == "npm" || p == "pnpm" || p == "yarn") {
		const size_t i = first_word(a, 1);
		if (i >= a.size()) return p == "yarn" ? with("js-install", a.size()) : r; // a bare yarn installs
		const std::string& s = a[i];
		if (watching(a)) return r;
		if (any_of(s, { "install", "i", "ci", "add", "update", "up", "upgrade", "remove", "rm", "uninstall", "dedupe", "prune", "audit", "outdated" }))
			return with("js-install", i);
		if (any_of(s, { "test", "t", "tst" })) return with("js-script", i);
		if (s == "run" || s == "run-script") {
			const size_t j = first_word(a, i + 1);
			if (j < a.size() && script_condensable(a[j])) return with("js-script", j);
			return r;
		}
		if (s == "exec" || s == "dlx" || s == "x") {
			std::vector<std::string> rest(a.begin() + static_cast<std::ptrdiff_t>(i) + 1, a.end());
			return resolve(rest);
		}
		// pnpm build / yarn lint: a script by its name
		if (p != "npm" && script_condensable(s)) return with("js-script", i);
		return r;
	}
	if (p == "npx" || p == "bunx") {
		const size_t i = first_word(a, 1);
		if (i >= a.size()) return r;
		std::vector<std::string> rest(a.begin() + static_cast<std::ptrdiff_t>(i), a.end());
		return resolve(rest);
	}
	if (p == "jest" || p == "vitest") {
		if (watching(a) || (p == "vitest" && a.size() > 1 && (a[1] == "watch" || a[1] == "dev"))) return r;
		return plain("js-test");
	}
	if (p == "pytest" || p == "py.test") return plain("pytest");
	if (p == "python" || p == "python3" || p == "py") {
		for (size_t i = 1; i + 1 < a.size(); ++i)
			if (a[i] == "-m") {
				if (a[i + 1] == "pytest") return with("pytest", i + 1);
				return r;
			}
		return r;
	}
	if (p == "uv" || p == "poetry" || p == "pipenv") {
		if (a.size() > 2 && a[1] == "run") {
			std::vector<std::string> rest(a.begin() + 2, a.end());
			return resolve(rest);
		}
		return r;
	}
	if (p == "make" || p == "gmake" || p == "mingw32-make" || p == "ninja") return plain("build");
	if (p == "cmake") {
		if (a.size() > 1 && (a[1] == "-E" || a[1] == "-P" || a[1] == "--help" || a[1] == "--version")) return r;
		return plain("build");
	}
	if (p == "ctest") return plain("ctest");
	if (p == "ls") return plain("ls");
	if (p == "find") {
		for (size_t i = 1; i < a.size(); ++i)
			if (any_of(a[i], { "-exec", "-execdir", "-ok", "-okdir", "-delete", "-fprint", "-fprintf", "-fls", "-printf", "-print0" })) return r;
		return plain("find");
	}
	if (p == "tree") return plain("tree");
	if (p == "grep" || p == "egrep" || p == "fgrep" || p == "rg") {
		if (has_arg(a, { "--json", "-z", "--null", "-Z", "--null-data" })) return r;
		return plain("grep");
	}
	if (p == "docker" || p == "docker-compose" || p == "podman") {
		size_t i = first_word(a, 1);
		bool compose = p == "docker-compose";
		if (i < a.size() && a[i] == "compose") {
			compose = true;
			i = first_word(a, i + 1);
		}
		if (i < a.size() && (a[i] == "buildx" || a[i] == "image" || a[i] == "container")) i = first_word(a, i + 1);
		if (i >= a.size()) return r;
		const std::string& s = a[i];
		if (s == "logs") return following(a) ? r : with("docker-logs", i);
		if (compose && (s == "up" || s == "start" || s == "restart")) {
			if (!has_arg(a, { "-d", "--detach", "--wait" })) return r; // attached: the services' logs for ever
			return with("docker", i);
		}
		if (any_of(s, { "build", "pull", "push", "ps", "images", "ls", "down", "stop", "rm", "create", "config", "top" })) return with("docker", i);
		return r;
	}
	if (p == "kubectl" || p == "oc") {
		const size_t i = first_word(a, 1);
		if (i >= a.size()) return r;
		const std::string& s = a[i];
		if (s == "logs") return following(a) ? r : with("kubectl-logs", i);
		if (s == "get" && has_arg(a, { "-w", "--watch", "--watch-only" })) return r;
		if (s == "rollout" && i + 1 < a.size() && a[i + 1] == "status" && !has_arg(a, { "--watch=false", "-w=false" })) return with("kubectl", i);
		if (any_of(s, { "get", "describe", "apply", "delete", "create", "top", "events", "diff", "explain" })) return with("kubectl", i);
		return r;
	}
	return r;
}

Lines split(std::string_view text) {
	Lines out;
	size_t start = 0;
	while (start < text.size()) {
		size_t end = text.find('\n', start);
		if (end == std::string_view::npos) end = text.size();
		out.emplace_back(text.substr(start, end - start));
		start = end + 1;
	}
	return out;
}

Lines run_filter(const std::string& filter, const Input& in, Lines lines) {
	if (filter == "git-status") return git_status(in, std::move(lines));
	if (filter == "git-diff") return git_diff(in, std::move(lines));
	if (filter == "git-show") return git_show(in, std::move(lines));
	if (filter == "git-log") return git_log(in, std::move(lines));
	if (filter == "cargo") return cargo(in, std::move(lines));
	if (filter == "go") return go(in, std::move(lines));
	if (filter == "js-install") return js_install(in, std::move(lines));
	if (filter == "js-script") return js_script(in, std::move(lines));
	if (filter == "js-test") return js_test(in, std::move(lines));
	if (filter == "pytest") return pytest(in, std::move(lines));
	if (filter == "build") return build(in, std::move(lines));
	if (filter == "ctest") return ctest(in, std::move(lines));
	if (filter == "ls") return ls(in, std::move(lines));
	if (filter == "find") return find(in, std::move(lines));
	if (filter == "tree") return tree(in, std::move(lines));
	if (filter == "grep") return grep(in, std::move(lines));
	if (filter == "docker") return docker(in, std::move(lines));
	if (filter == "kubectl") return kubectl(in, std::move(lines));
	if (filter == "docker-logs" || filter == "kubectl-logs") return logs(in, std::move(lines));
	return lines;
}

bool diff_like(const std::string& filter) { return filter == "git-diff" || filter == "git-show" || filter == "git-log"; }

} // namespace

std::string program_name(std::string_view argv0) {
	const size_t slash = argv0.find_last_of("/\\");
	std::string name = lower(slash == std::string_view::npos ? argv0 : argv0.substr(slash + 1));
	for (const char* ext : { ".exe", ".cmd", ".bat", ".com" })
		if (name.size() > 4 && name.ends_with(ext)) {
			name.resize(name.size() - 4);
			break;
		}
	return name;
}

std::string filter_of(const std::vector<std::string>& argv) { return resolve(argv).filter; }

int64_t estimate_tokens(std::string_view text) { return static_cast<int64_t>((text.size() + 3) / 4); }

size_t count_lines(std::string_view text) {
	if (text.empty()) return 0;
	size_t n = static_cast<size_t>(std::count(text.begin(), text.end(), '\n'));
	if (text.back() != '\n') ++n;
	return n;
}

std::string clean(std::string_view text) {
	std::string out;
	out.reserve(text.size());
	std::string line; // the current line as drawn so far (a \r starts it again)
	std::string drawn; // what was on it before the last \r (kept when nothing is drawn after)
	auto end_line = [&] {
		if (line.empty() && !drawn.empty()) line = drawn;
		out += line;
		out += '\n';
		line.clear();
		drawn.clear();
	};
	for (size_t i = 0; i < text.size(); ++i) {
		const char c = text[i];
		if (c == '\x1b' && i + 1 < text.size()) {
			const char k = text[i + 1];
			if (k == '[') { // CSI: parameters, then a final byte 0x40-0x7e
				size_t j = i + 2;
				while (j < text.size() && !(text[j] >= 0x40 && text[j] <= 0x7e)) ++j;
				if (j < text.size() && text[j] == 'K') drawn.clear(); // erased: what a \r left there is gone
				i = j;
				continue;
			}
			if (k == ']') { // OSC: up to BEL or ESC backslash
				size_t j = i + 2;
				while (j < text.size() && text[j] != '\x07' && !(text[j] == '\x1b' && j + 1 < text.size() && text[j + 1] == '\\')) ++j;
				i = (j < text.size() && text[j] == '\x1b') ? j + 1 : j;
				continue;
			}
			++i; // a two-byte escape (ESC 7, ESC =, ...)
			continue;
		}
		if (c == '\r') {
			if (i + 1 < text.size() && text[i + 1] == '\n') continue; // \r\n: the \n ends it
			if (!line.empty()) drawn = line;
			line.clear();
			continue;
		}
		if (c == '\n') {
			end_line();
			continue;
		}
		if (c == '\b') {
			if (!line.empty()) line.pop_back();
			continue;
		}
		line += c;
	}
	if (!line.empty() || !drawn.empty()) {
		if (line.empty()) line = drawn;
		out += line; // no line end where the output had none
	}
	return out;
}

std::string condense(const std::vector<std::string>& argv, std::string_view output, int exit_code, Stats& stats) {
	stats = Stats{};
	stats.bytes_in = output.size();
	stats.lines_in = count_lines(output);
	Resolved r = resolve(argv);
	if (r.filter.empty() || output.empty()) {
		stats.bytes_out = stats.bytes_in;
		stats.lines_out = stats.lines_in;
		return std::string(output);
	}
	stats.filter = r.filter;
	r.input.exit_code = exit_code;
	const std::string cleaned = clean(output);
	Lines lines = run_filter(r.filter, r.input, split(cleaned));
	cut_long(lines, diff_like(r.filter) ? 1000 : 2000);
	if (diff_like(r.filter)) { // a diff's lines are its content: only the trailing blank ones go
		while (!lines.empty() && lines.back().empty()) lines.pop_back();
	} else {
		squeeze_blank(lines);
		collapse_repeats(lines);
	}
	std::string text;
	for (const std::string& l : lines) {
		text += l;
		text += '\n';
	}
	// a failure never comes back empty: what it printed is shown then (cleaned)
	if (text.empty() && exit_code != 0) text = cleaned;
	// never longer than what came in (a filter's notes on a tiny output)
	if (text.size() >= output.size()) {
		stats.filter.clear();
		stats.bytes_out = stats.bytes_in;
		stats.lines_out = stats.lines_in;
		return std::string(output);
	}
	stats.bytes_out = text.size();
	stats.lines_out = count_lines(text);
	stats.tokens_saved = std::max<int64_t>(0, estimate_tokens(output) - estimate_tokens(text));
	return text;
}

} // namespace ed::condense
