#include "features/ripgrep.hpp"

#include "core/brand.hpp"
#include "core/files.hpp"
#include "core/json.hpp"
#include "core/process.hpp"
#include "workspace/file_index.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <utility>

namespace ed::ripgrep {

namespace {

std::string_view trim(std::string_view s) {
	while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
	while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.remove_suffix(1);
	return s;
}

std::vector<std::string> split_list(std::string_view text) {
	std::vector<std::string> out;
	size_t start = 0;
	while (start <= text.size()) {
		size_t end = text.find(',', start);
		if (end == std::string_view::npos) end = text.size();
		const std::string_view piece = trim(text.substr(start, end - start));
		if (!piece.empty()) out.emplace_back(piece);
		start = end + 1;
	}
	return out;
}

// characters rg's globs (or a type definition) read as syntax, beyond * and ?
bool has_glob_syntax(std::string_view s) { return s.find_first_of("[]{}\\!,:") != std::string_view::npos; }
bool has_wildcard(std::string_view s) { return s.find_first_of("*?") != std::string_view::npos; }

// the leading folders two folder paths share ("a/b/c", "a/bx" -> "a")
std::string common_folder(std::string_view a, std::string_view b) {
	size_t end = 0; // the end of the last whole component both have
	for (size_t i = 0;; ++i) {
		const bool a_end = i == a.size() || a[i] == '/';
		const bool b_end = i == b.size() || b[i] == '/';
		if (a_end && b_end) {
			end = i;
			if (i == a.size() || i == b.size()) break;
			continue;
		}
		if (a_end || b_end || a[i] != b[i]) break;
	}
	return std::string(a.substr(0, end));
}

bool absolute_index_path(std::string_view p) {
	return (!p.empty() && p.front() == '/') || (p.size() >= 3 && p[1] == ':' && (p[2] == '/' || p[2] == '\\'));
}

} // namespace

// ---------------------------------------------------------------------------
//  Where rg is
// ---------------------------------------------------------------------------

std::string locate_in(const fs::path& exe_dir, const char* env, bool search_path) {
	std::error_code ec;
	if (env && *env) {
		const std::string_view v(env);
		if (v == "none" || v == "off" || v == "0") return {};
		return fs::is_regular_file(fs::path(std::string(v)), ec) ? std::string(v) : std::string();
	}
#ifdef _WIN32
	const char* name = "rg.exe";
#else
	const char* name = "rg";
#endif
	if (!exe_dir.empty()) {
		const fs::path bundled = exe_dir / name;
		if (fs::is_regular_file(bundled, ec)) return bundled.string();
	}
	return search_path ? Process::which("rg") : std::string();
}

const std::string& locate() {
	static const std::string found = locate_in(files::executable_dir(), brand::env("RG"), true);
	return found;
}

// ---------------------------------------------------------------------------
//  The command line
// ---------------------------------------------------------------------------

std::vector<std::string> arguments(const Request& r) {
	std::vector<std::string> a = { "--json", "--no-config", "--hidden", "--follow", "--encoding=none", "--path-separator=/" };
	a.push_back(r.options.match_case ? "--case-sensitive" : "--ignore-case");
	if (!r.options.regex) a.push_back("--fixed-strings");
	if (r.options.whole_word) a.push_back("--word-regexp");
	if (r.context > 0) a.push_back("--context=" + std::to_string(r.context));
	if (r.max_count > 0) a.push_back("--max-count=" + std::to_string(r.max_count));
	if (r.max_filesize > 0) a.push_back("--max-filesize=" + std::to_string(r.max_filesize));
	if (!r.respect_gitignore) a.push_back("--no-ignore");
	if (!r.include_types.empty()) {
		for (const std::string& g : r.include_types) a.push_back("--type-add=odininclude:" + g);
		a.push_back("--type=odininclude");
	}
	for (const std::string& g : r.globs) a.push_back("--glob=" + g);
	a.push_back("--regexp=" + r.pattern);
	a.push_back(".");
	return a;
}

std::vector<std::string> globs(std::string_view exclude, const std::vector<std::string>& excluded_dirs, std::string_view prefix) {
	std::vector<std::string> out;
	for (std::string_view name : file_index::skipped_dirs()) out.push_back("!" + std::string(name) + "/");
	for (const std::string& p : split_list(exclude)) {
		// a plain name: GlobList drops a file of that name and everything in a folder of that name, as rg's "!name"
		if (p.find('/') == std::string::npos && !has_wildcard(p) && !has_glob_syntax(p)) out.push_back("!" + p);
	}
	for (const std::string& dir : excluded_dirs) {
		if (prefix.empty() ? absolute_index_path(dir) : !dir.starts_with(prefix)) continue;
		const std::string rel = dir.substr(prefix.size());
		if (rel.empty() || has_glob_syntax(rel) || has_wildcard(rel)) continue;
		out.push_back("!/" + rel + "/");
	}
	return out;
}

std::vector<std::string> include_types(std::string_view include) {
	std::vector<std::string> list = split_list(include);
	for (const std::string& p : list) {
		if (p.find('/') != std::string::npos || !has_wildcard(p) || has_glob_syntax(p)) return {};
	}
	return list;
}

// ---------------------------------------------------------------------------
//  Its JSON output
// ---------------------------------------------------------------------------

std::string decode_base64(std::string_view text) {
	auto value = [](char c) -> int {
		if (c >= 'A' && c <= 'Z') return c - 'A';
		if (c >= 'a' && c <= 'z') return c - 'a' + 26;
		if (c >= '0' && c <= '9') return c - '0' + 52;
		if (c == '+' || c == '-') return 62;
		if (c == '/' || c == '_') return 63;
		return -1;
	};
	std::string out;
	out.reserve(text.size() * 3 / 4);
	unsigned buffer = 0;
	int bits = 0;
	for (char c : text) {
		if (c == '=') break;
		const int v = value(c);
		if (v < 0) continue; // whitespace
		buffer = (buffer << 6) | static_cast<unsigned>(v);
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			out.push_back(static_cast<char>((buffer >> bits) & 0xFF));
		}
	}
	return out;
}

namespace {

// {"text": "..."} or {"bytes": "<base64>"}
std::string data_of(const Json& v) {
	if (v.has("text")) return v["text"].as_string();
	if (v.has("bytes")) return decode_base64(v["bytes"].as_string());
	return {};
}

} // namespace

std::optional<Event> parse_event(std::string_view line) {
	const std::optional<Json> json = Json::parse(line);
	if (!json || !json->is_object()) return std::nullopt;
	Event e;
	const std::string& type = (*json)["type"].as_string();
	if (type == "begin") e.type = Event::Type::Begin;
	else if (type == "match") e.type = Event::Type::Match;
	else if (type == "context") e.type = Event::Type::Context;
	else if (type == "end") e.type = Event::Type::End;
	else if (type == "summary") e.type = Event::Type::Summary;
	const Json& data = (*json)["data"];
	e.path = data_of(data["path"]);
#ifdef _WIN32
	// --json gives the path as rg walked it (".\\src\\a.c"): --path-separator does not apply there
	std::replace(e.path.begin(), e.path.end(), '\\', '/');
#endif
	if (e.path.starts_with("./")) e.path.erase(0, 2);
	e.lines = data_of(data["lines"]);
	e.line_number = data["line_number"].as_int(0);
	for (const Json& m : data["submatches"].items()) e.submatches.push_back({ m["start"].as_int(), m["end"].as_int() });
	return e;
}

void LineBuffer::feed(std::string_view chunk, const std::function<void(std::string_view)>& on_line) {
	size_t start = 0;
	for (;;) {
		const size_t nl = chunk.find('\n', start);
		if (nl == std::string_view::npos) break;
		if (pending_.empty()) on_line(chunk.substr(start, nl - start));
		else {
			pending_.append(chunk.substr(start, nl - start));
			on_line(pending_);
			pending_.clear();
		}
		start = nl + 1;
	}
	pending_.append(chunk.substr(start));
}

void LineBuffer::finish(const std::function<void(std::string_view)>& on_line) {
	if (!pending_.empty()) on_line(pending_);
	pending_.clear();
}

void add_hits(const Event& match, std::vector<text_search::Hit>& hits, size_t max_hits) {
	std::string_view line = match.lines;
	if (!line.empty() && line.back() == '\n') line.remove_suffix(1);
	if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
	for (const Submatch& s : match.submatches) {
		if (hits.size() >= max_hits) return;
		const int end = std::min(s.end, static_cast<int>(line.size()));
		if (s.start < 0 || end <= s.start) continue; // an empty match selects nothing (the built-in engine skips it too)
		hits.push_back({ match.line_number - 1, s.start, end - s.start, text_search::preview_of(line, s.start) });
	}
}

// ---------------------------------------------------------------------------
//  Running it
// ---------------------------------------------------------------------------

Outcome classify(int exit_code, std::string_view err, bool any_event) {
	if (exit_code == 0 || exit_code == 1) return Outcome::Done;
	if (exit_code != 2) return Outcome::Failed;
	if (err.find("regex parse error") != std::string_view::npos || err.find("error parsing regex") != std::string_view::npos ||
		err.find("regex could not be compiled") != std::string_view::npos)
		return Outcome::RegexError;
	// errors on single paths (permission, a broken link, a loop of links): the rest was searched
	size_t start = 0;
	while (start < err.size()) {
		size_t end = err.find('\n', start);
		if (end == std::string_view::npos) end = err.size();
		const std::string_view line = trim(err.substr(start, end - start));
		if (!line.empty() && line.find("(os error") == std::string_view::npos && line.find("File system loop") == std::string_view::npos &&
			line.find("No such file") == std::string_view::npos && line.find("Permission denied") == std::string_view::npos)
			return any_event ? Outcome::Done : Outcome::Failed;
		start = end + 1;
	}
	return Outcome::Done;
}

Result run(const std::string& rg, const std::vector<std::string>& args, const fs::path& cwd, const std::atomic<bool>* cancelled,
	const std::function<bool(const Event&)>& on_event) {
	struct Shared {
		std::mutex mutex;
		std::condition_variable cv;
		bool exited = false;
		int code = -1;
		std::string err;
		std::atomic<bool> stop{ false };
		bool any_event = false; // reader thread only until exited
		LineBuffer lines;
	};
	auto shared = std::make_shared<Shared>();
	std::vector<std::string> argv;
	argv.reserve(args.size() + 1);
	argv.push_back(rg);
	argv.insert(argv.end(), args.begin(), args.end());
	auto on_line = [shared, &on_event](std::string_view line) {
		if (shared->stop || line.empty()) return;
		const std::optional<Event> e = parse_event(line);
		if (!e) return;
		shared->any_event = true;
		if (!on_event(*e)) {
			shared->stop = true;
			shared->cv.notify_all();
		}
	};
	std::unique_ptr<Process> process = Process::spawn_tree(
		argv, cwd, [shared, on_line](std::string_view chunk) { shared->lines.feed(chunk, on_line); },
		[shared, on_line](int code) {
			shared->lines.finish(on_line);
			std::lock_guard lock(shared->mutex);
			shared->exited = true;
			shared->code = code;
			shared->cv.notify_all();
		},
		{},
		[shared](std::string_view chunk) {
			std::lock_guard lock(shared->mutex);
			if (shared->err.size() < 64 * 1024) shared->err.append(chunk);
		});
	Result result;
	if (!process) {
		result.message = "cannot run " + rg;
		return result;
	}
	bool killed = false;
	{
		std::unique_lock lock(shared->mutex);
		while (!shared->exited) {
			shared->cv.wait_for(lock, std::chrono::milliseconds(40));
			if (!killed && (shared->stop || (cancelled && cancelled->load()))) {
				killed = true;
				lock.unlock();
				process->kill();
				lock.lock();
			}
		}
	}
	process.reset(); // joins the readers: stderr is complete
	std::lock_guard lock(shared->mutex);
	result.exit_code = shared->code;
	if (cancelled && cancelled->load()) result.outcome = Outcome::Cancelled;
	else if (shared->stop) result.outcome = Outcome::Stopped;
	else {
		result.outcome = classify(shared->code, shared->err, shared->any_event);
		if (result.outcome != Outcome::Done) result.message = std::string(trim(shared->err));
	}
	return result;
}

// ---------------------------------------------------------------------------
//  Where it runs, and the built-in side
// ---------------------------------------------------------------------------

std::vector<SearchRoot> plan_roots(const std::vector<SearchRoot>& candidates, const std::vector<std::string>& paths, std::vector<std::string>* leftover) {
	struct Group {
		bool any = false;
		std::string common; // folder below the candidate holding every path so far ("" its own folder)
	};
	std::vector<Group> groups(candidates.size());
	for (const std::string& path : paths) {
		int best = -1;
		for (size_t i = 0; i < candidates.size(); ++i) {
			const std::string& prefix = candidates[i].prefix;
			const bool fits = prefix.empty() ? !absolute_index_path(path) : path.size() > prefix.size() && path.starts_with(prefix);
			if (fits && (best < 0 || prefix.size() > candidates[static_cast<size_t>(best)].prefix.size())) best = static_cast<int>(i);
		}
		if (best < 0) {
			if (leftover) leftover->push_back(path);
			continue;
		}
		Group& g = groups[static_cast<size_t>(best)];
		const std::string_view rel = std::string_view(path).substr(candidates[static_cast<size_t>(best)].prefix.size());
		const size_t slash = rel.rfind('/');
		const std::string_view folder = slash == std::string_view::npos ? std::string_view() : rel.substr(0, slash);
		if (!g.any) {
			g.any = true;
			g.common = std::string(folder);
			continue;
		}
		if (g.common.empty()) continue; // its own folder already
		if (folder.starts_with(g.common) && (folder.size() == g.common.size() || folder[g.common.size()] == '/')) continue;
		g.common = common_folder(g.common, folder);
	}
	std::vector<SearchRoot> out;
	for (size_t i = 0; i < candidates.size(); ++i) {
		if (!groups[i].any) continue;
		SearchRoot r = candidates[i];
		if (!groups[i].common.empty()) {
			r.dir /= fs::path(groups[i].common);
			r.prefix += groups[i].common + "/";
		}
		out.push_back(std::move(r));
	}
	return out;
}

std::string index_path(const SearchRoot& root, std::string_view path) {
	if (path.starts_with("./")) path.remove_prefix(2);
	return root.prefix + std::string(path);
}

std::vector<text_search::FileHits> override_hits(const std::unordered_map<std::string, std::string>& overrides, const Matcher& matcher,
	const std::unordered_set<std::string>* wanted, size_t max_hits_per_file) {
	std::map<std::string_view, std::string_view> sorted;
	for (const auto& [path, text] : overrides) {
		if (!wanted || wanted->count(path)) sorted.emplace(path, text);
	}
	std::vector<text_search::FileHits> out;
	for (const auto& [path, text] : sorted) {
		std::vector<text_search::Hit> hits = text_search::search(text, matcher, max_hits_per_file);
		if (!hits.empty()) out.push_back({ std::string(path), std::move(hits) });
	}
	return out;
}

std::vector<text_search::FileHits> merge_overrides(std::vector<text_search::FileHits> from_rg, const std::unordered_map<std::string, std::string>& overrides,
	const Matcher& matcher, const std::unordered_set<std::string>* wanted, size_t max_hits_per_file) {
	std::erase_if(from_rg, [&](const text_search::FileHits& f) { return overrides.count(f.path) > 0; });
	for (auto& f : override_hits(overrides, matcher, wanted, max_hits_per_file)) from_rg.push_back(std::move(f));
	return from_rg;
}

} // namespace ed::ripgrep
