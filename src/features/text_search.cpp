#include "features/text_search.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#include <deque>
#include <fstream>

namespace ed {

namespace {

char lower(char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); }

std::string to_lower(std::string_view s) {
	std::string out(s);
	for (char& c : out) c = lower(c);
	return out;
}

std::string_view trim(std::string_view s) {
	while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
	while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.remove_suffix(1);
	return s;
}

} // namespace

// ---------------------------------------------------------------------------
//  Matcher
// ---------------------------------------------------------------------------

Matcher::Matcher(std::string_view query, SearchOptions options) : options_(options) {
	if (query.empty()) return;
	if (options.regex) {
		std::string pattern(query);
		if (options.whole_word) pattern = "\\b(?:" + pattern + ")\\b";
		auto flags = std::regex::ECMAScript | std::regex::optimize;
		if (!options.match_case) flags |= std::regex::icase;
		try {
			regex_.emplace(pattern, flags);
			valid_ = true;
		} catch (const std::regex_error&) {
			bad_regex_ = true;
		}
		return;
	}
	needle_ = options.match_case ? std::string(query) : to_lower(query);
	valid_ = true;
}

bool Matcher::is_word(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || (static_cast<unsigned char>(c) & 0x80); }

bool Matcher::word_ok(std::string_view line, size_t at, size_t length) const {
	if (!options_.whole_word) return true;
	if (at > 0 && is_word(line[at - 1])) return false;
	if (at + length < line.size() && is_word(line[at + length])) return false;
	return true;
}

void Matcher::find(std::string_view line, std::vector<Hit>& hits) const {
	hits.clear();
	if (!valid_ || line.empty()) return;
	if (regex_) {
		for (std::cregex_iterator it(line.data(), line.data() + line.size(), *regex_), end; it != end; ++it) {
			const auto& m = *it;
			if (m.length(0) == 0) continue; // empty matches would select nothing
			hits.push_back({ static_cast<int>(m.position(0)), static_cast<int>(m.length(0)) });
		}
		return;
	}
	std::string folded;
	std::string_view haystack = line;
	if (!options_.match_case) {
		folded = to_lower(line);
		haystack = folded;
	}
	size_t at = 0;
	while ((at = haystack.find(needle_, at)) != std::string_view::npos) {
		if (word_ok(line, at, needle_.size())) {
			hits.push_back({ static_cast<int>(at), static_cast<int>(needle_.size()) });
			at += needle_.size();
		} else {
			at += 1;
		}
	}
}

bool Matcher::contains(std::string_view line) const {
	if (!valid_) return false;
	if (regex_) {
		std::cmatch m;
		return std::regex_search(line.data(), line.data() + line.size(), m, *regex_);
	}
	std::vector<Hit> hits;
	find(line, hits);
	return !hits.empty();
}

std::string Matcher::replacement(std::string_view matched, std::string_view replace) const {
	if (!regex_) return std::string(replace);
	std::string out;
	std::regex_replace(std::back_inserter(out), matched.begin(), matched.end(), *regex_, std::string(replace),
		std::regex_constants::format_first_only);
	return out;
}

std::string Matcher::replace_all(std::string_view text, std::string_view replace, int& count) const {
	count = 0;
	std::string out;
	out.reserve(text.size());
	std::vector<Hit> hits;
	size_t start = 0;
	for (;;) {
		const size_t end = text.find('\n', start);
		const std::string_view line = text.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start);
		find(line, hits);
		size_t copied = 0;
		for (const Hit& h : hits) {
			out.append(line.substr(copied, static_cast<size_t>(h.column) - copied));
			out += replacement(line.substr(static_cast<size_t>(h.column), static_cast<size_t>(h.length)), replace);
			copied = static_cast<size_t>(h.column + h.length);
			++count;
		}
		out.append(line.substr(copied));
		if (end == std::string_view::npos) break;
		out += '\n';
		start = end + 1;
	}
	return out;
}

// ---------------------------------------------------------------------------
//  Globs
// ---------------------------------------------------------------------------

GlobList::GlobList(std::string_view text) {
	size_t start = 0;
	while (start <= text.size()) {
		size_t end = text.find(',', start);
		if (end == std::string_view::npos) end = text.size();
		const std::string_view piece = trim(text.substr(start, end - start));
		if (!piece.empty()) patterns_.emplace_back(piece);
		start = end + 1;
	}
}

bool GlobList::match(std::string_view p, std::string_view t) {
	// "**" any characters (and "**/" any folders, none included), "*" any but '/', "?" one but '/'
	if (p.empty()) return t.empty();
	if (p.size() >= 2 && p[0] == '*' && p[1] == '*') {
		std::string_view rest = p.substr(2);
		const bool folders = !rest.empty() && rest.front() == '/';
		if (folders) rest.remove_prefix(1);
		for (size_t i = 0; i <= t.size(); ++i) {
			if (folders && i > 0 && t[i - 1] != '/') continue;
			if (match(rest, t.substr(i))) return true;
		}
		return false;
	}
	if (p[0] == '*') {
		for (size_t i = 0; i <= t.size(); ++i) {
			if (match(p.substr(1), t.substr(i))) return true;
			if (i < t.size() && t[i] == '/') break;
		}
		return false;
	}
	if (t.empty()) return false;
	if (p[0] == '?' ? t[0] == '/' : p[0] != t[0]) return false;
	return match(p.substr(1), t.substr(1));
}

bool GlobList::matches(std::string_view path) const {
	const size_t slash = path.rfind('/');
	const std::string_view name = slash == std::string_view::npos ? path : path.substr(slash + 1);
	for (const auto& pattern : patterns_) {
		if (pattern.find('/') == std::string::npos) {
			if (match(pattern, name)) return true;
			// "build" excludes a folder anywhere
			if (pattern.find_first_of("*?") == std::string::npos) {
				const std::string inner = "/" + pattern + "/";
				if (("/" + std::string(path)).find(inner) != std::string::npos) return true;
			}
		} else {
			std::string_view pat = pattern;
			if (!pat.empty() && pat.front() == '/') pat.remove_prefix(1);
			if (match(pat, path)) return true;
			// "src/" or "src" with a slash: everything below
			if (!pat.empty() && pat.back() == '/' && path.substr(0, pat.size()) == pat) return true;
		}
	}
	return false;
}


// ---------------------------------------------------------------------------
//  Searching texts and trees
// ---------------------------------------------------------------------------

namespace text_search {

bool looks_binary(std::string_view data) {
	return std::memchr(data.data(), '\0', std::min<size_t>(data.size(), 8192)) != nullptr;
}

std::string preview_of(std::string_view line, int column) {
	size_t start = 0;
	while (start < line.size() && (line[start] == ' ' || line[start] == '\t')) ++start;
	// long lines: start a little before the match
	if (static_cast<size_t>(column) > start + kPreviewLength / 2) start = static_cast<size_t>(column) - 40;
	// never cut a UTF-8 character in two
	while (start > 0 && start < line.size() && (static_cast<unsigned char>(line[start]) & 0xC0) == 0x80) --start;
	std::string out(line.substr(std::min(start, line.size()), kPreviewLength));
	while (!out.empty() && (static_cast<unsigned char>(out.back()) & 0xC0) == 0x80) out.pop_back();
	if (!out.empty() && (static_cast<unsigned char>(out.back()) & 0xC0) == 0xC0) out.pop_back();
	return out;
}

std::vector<Hit> search(std::string_view text, const Matcher& matcher, size_t max_hits) {
	std::vector<Hit> out;
	std::vector<Matcher::Hit> hits;
	size_t start = 0;
	int line_index = 0;
	for (;;) {
		const size_t end = text.find('\n', start);
		std::string_view line = text.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start);
		if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
		matcher.find(line, hits);
		for (const auto& h : hits) {
			if (out.size() >= max_hits) break;
			out.push_back({ line_index, h.column, h.length, preview_of(line, h.column) });
		}
		if (end == std::string_view::npos || out.size() >= max_hits) break;
		start = end + 1;
		++line_index;
	}
	return out;
}

namespace {

bool read_file(const std::filesystem::path& path, std::string& out) {
	std::ifstream file(path, std::ios::binary);
	if (!file) return false;
	file.seekg(0, std::ios::end);
	const std::streamoff size = file.tellg();
	if (size < 0) return false;
	out.resize(static_cast<size_t>(size));
	file.seekg(0, std::ios::beg);
	file.read(out.data(), size);
	return static_cast<bool>(file) || file.eof();
}

} // namespace

TreeSummary search_tree(const TreeQuery& q, const std::atomic<bool>& cancelled, const std::function<void(std::vector<FileHits>&&)>& emit) {
	namespace fs = std::filesystem;
	TreeSummary summary;
	std::vector<FileHits> batch;
	auto last_emit = std::chrono::steady_clock::now();
	auto flush = [&] {
		if (batch.empty()) return;
		emit(std::move(batch));
		batch.clear();
		last_emit = std::chrono::steady_clock::now();
	};
	// breadth-first: the top of the tree answers first
	std::deque<std::pair<fs::path, std::string>> folders{ { q.root, std::string() } };
	std::string data;
	while (!folders.empty()) {
		if (cancelled) {
			summary.cancelled = true;
			break;
		}
		auto [folder, prefix] = std::move(folders.front());
		folders.pop_front();
		std::error_code error;
		std::vector<std::pair<std::string, bool>> children;
		for (fs::directory_iterator it(folder, fs::directory_options::skip_permission_denied, error), end; !error && it != end; it.increment(error)) {
			const fs::directory_entry& entry = *it;
			std::error_code e;
			const bool link = entry.is_symlink(e);
			if (link && q.no_links) continue;
			const bool dir = !link && entry.is_directory(e);
			if (!dir && !entry.is_regular_file(e)) continue;
			children.emplace_back(entry.path().filename().string(), dir);
		}
		std::sort(children.begin(), children.end());
		for (const auto& [name, dir] : children) {
			if (cancelled) break;
			const std::string rel = prefix.empty() ? name : prefix + "/" + name;
			if (dir) {
				if (q.skip_dir && q.skip_dir(name)) continue;
				folders.emplace_back(folder / name, rel);
				continue;
			}
			if (!q.include.empty() && !q.include.matches(rel)) continue;
			if (!q.exclude.empty() && q.exclude.matches(rel)) continue;
			std::string_view text;
			if (auto it = q.overrides.find(rel); it != q.overrides.end()) {
				text = it->second;
			} else {
				std::error_code e;
				const auto size = fs::file_size(folder / name, e);
				if (e || size == 0 || (q.max_file_size && size > q.max_file_size)) continue;
				if (!read_file(folder / name, data) || looks_binary(data)) continue;
				text = data;
			}
			std::vector<Hit> hits = search(text, q.matcher, std::min(kMaxHitsPerFile, q.max_hits - summary.hits));
			if (hits.empty()) continue;
			summary.hits += hits.size();
			++summary.files;
			batch.push_back({ rel, std::move(hits) });
			if (batch.size() >= 32 || std::chrono::steady_clock::now() - last_emit > std::chrono::milliseconds(60)) flush();
			if (summary.hits >= q.max_hits) {
				summary.limited = true;
				flush();
				return summary;
			}
		}
	}
	flush();
	return summary;
}

} // namespace text_search
} // namespace ed
