#include "features/index_search.hpp"

#include "core/files.hpp"
#include "core/fuzzy.hpp"
#include "features/text_search.hpp"
#include "workspace/search_scope.hpp"

#include <algorithm>
#include <format>
#include <functional>
#include <map>
#include <optional>
#include <unordered_map>

namespace ed::index_search {

namespace {

constexpr size_t kLineMax = 200;   // bytes of a line shown
constexpr size_t kCountMax = 5000; // matches counted at most (then "at least")

std::string shown_line(std::string_view line) {
	size_t i = 0;
	while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
	std::string s(line.substr(i));
	if (s.size() > kLineMax) {
		size_t at = kLineMax;
		while (at > 0 && (static_cast<unsigned char>(s[at]) & 0xC0) == 0x80) --at;
		s = s.substr(0, at) + "\xE2\x80\xA6";
	}
	return s;
}

bool wanted(const File& f, std::string_view under, const GlobList& glob) {
	if (!under.empty() && !scope::is_under(f.index_path, under)) return false;
	return glob.empty() || glob.matches(f.index_path);
}

std::vector<std::string_view> split_lines(std::string_view text) {
	std::vector<std::string_view> lines;
	size_t start = 0;
	while (start <= text.size()) {
		const size_t end = text.find('\n', start);
		std::string_view line = text.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start);
		if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
		lines.push_back(line);
		if (end == std::string_view::npos) break;
		start = end + 1;
	}
	if (!lines.empty() && lines.back().empty()) lines.pop_back(); // the newline at the end
	return lines;
}

} // namespace

namespace {

// the hits of one file (0-based line numbers, ascending) and a way to its lines (nullopt past its end)
using LineAt = std::function<std::optional<std::string_view>(size_t)>;

struct Output {
	std::string out;
	size_t shown = 0, total = 0, files_with = 0, searched = 0;
	bool cut_by_size = false;
};

// one file's block: its hits shown (up to max_results in all), their context merged into runs
void add_file(Output& o, const File& f, const std::vector<size_t>& hits, const LineAt& line_at, int context, size_t max_results, size_t max_chars) {
	if (hits.empty()) return;
	++o.files_with;
	o.total += hits.size();
	if (o.shown >= max_results || o.cut_by_size) return; // counted only
	std::string block;
	const size_t shown_before = o.shown;
	size_t last = std::string::npos; // the last line written
	for (size_t h : hits) {
		if (o.shown >= max_results) break;
		const size_t from = h >= static_cast<size_t>(context) ? h - static_cast<size_t>(context) : 0;
		const size_t to = h + static_cast<size_t>(context);
		if (last != std::string::npos && from > last + 1) block += "--\n";
		for (size_t i = (last == std::string::npos || from > last) ? from : last + 1; i <= to; ++i) {
			const std::optional<std::string_view> line = line_at(i);
			if (!line) {
				if (i > h) break; // past the end of the file
				continue;
			}
			const bool is_hit = std::binary_search(hits.begin(), hits.end(), i);
			block += std::format("{}{}{}{} {}\n", f.shown, is_hit ? ':' : '-', i + 1, is_hit ? ':' : '-', shown_line(*line));
			last = i;
		}
		++o.shown;
	}
	if (o.out.size() + block.size() > max_chars) {
		o.cut_by_size = true;
		o.shown = shown_before; // the hits of this file not shown after all
		return;
	}
	if (!o.out.empty()) o.out += "--\n";
	o.out += block;
}

// the built-in search of one file on disk; false when it is not searched (too big, binary, unreadable)
bool search_file(Output& o, const File& f, const Matcher& matcher, const Query& query, int context, size_t max_results, std::string& data) {
	std::error_code ec;
	const auto size = fs::file_size(f.absolute, ec);
	if (ec || size == 0 || (query.max_file_size && size > query.max_file_size)) return false;
	if (!files::read(f.absolute, data) || text_search::looks_binary(data)) return false;
	++o.searched;
	const std::vector<std::string_view> lines = split_lines(data);
	std::vector<size_t> hits;
	for (size_t i = 0; i < lines.size(); ++i) {
		if (matcher.contains(lines[i])) hits.push_back(i);
	}
	add_file(o, f, hits, [&](size_t i) -> std::optional<std::string_view> {
		if (i < lines.size()) return lines[i];
		return std::nullopt;
	}, context, max_results, query.max_chars);
	return true;
}

std::string summary(const Output& o, const Query& query, std::string_view under) {
	if (o.total == 0) return std::format("No match for {} in {} files of the workspace's index{}.", query.text, o.searched,
		under.empty() && query.glob.empty() ? "" : " (with the path / glob given)");
	std::string head = std::format("{}{} match{} in {} file{}", o.total >= kCountMax ? "at least " : "", o.total, o.total == 1 ? "" : "es", o.files_with,
		o.files_with == 1 ? "" : "s");
	if (o.shown < o.total) {
		head += std::format(", {} shown. {}{} more matches, narrow the query (a path, a glob, a more precise pattern).", o.shown,
			o.total >= kCountMax ? "at least " : "", o.total - o.shown);
	}
	return head + "\n" + o.out;
}

// With ripgrep (features/ripgrep): rg finds the matching lines and their context in the wanted files; the
// output is the built-in one's, files in the index's order. nullopt: rg failed or refused the pattern (Rust's
// dialect), the built-in search answers.
std::optional<std::string> grep_rg(const std::vector<File>& files, const Query& query, const std::atomic<bool>* cancelled, const Matcher& matcher,
	const GlobList& glob, const std::string& under, int context, size_t max_results) {
	std::unordered_map<std::string_view, size_t> by_path; // index path -> its place in `files`
	std::vector<std::string> paths;
	for (size_t i = 0; i < files.size(); ++i) {
		if (!wanted(files[i], under, glob)) continue;
		by_path.emplace(files[i].index_path, i);
		paths.push_back(files[i].index_path);
	}
	std::vector<std::string> leftover;
	const std::vector<ripgrep::SearchRoot> roots = ripgrep::plan_roots(query.roots, paths, &leftover);
	struct Found {
		std::vector<size_t> hits;
		std::unordered_map<size_t, std::string> lines;
	};
	std::map<size_t, Found> found; // by place in `files`
	size_t total = 0;
	ripgrep::Request request;
	request.pattern = query.text;
	request.options.regex = query.regex;
	request.options.match_case = query.match_case;
	request.context = context;
	request.max_filesize = query.max_file_size;
	request.respect_gitignore = query.respect_gitignore;
	request.include_types = ripgrep::include_types(query.glob);
	for (const ripgrep::SearchRoot& root : roots) {
		if ((cancelled && cancelled->load()) || total >= kCountMax) break;
		request.globs = ripgrep::globs("", {}, root.prefix);
		Found* current = nullptr;
		size_t current_index = 0;
		Found pending;
		const ripgrep::Result r = ripgrep::run(query.rg, ripgrep::arguments(request), root.dir, cancelled, [&](const ripgrep::Event& e) {
			auto text = [&] {
				std::string_view line = e.lines;
				if (!line.empty() && line.back() == '\n') line.remove_suffix(1);
				if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
				return std::string(line);
			};
			switch (e.type) {
			case ripgrep::Event::Type::Begin: {
				const auto it = by_path.find(ripgrep::index_path(root, e.path));
				current = it == by_path.end() ? nullptr : &pending;
				if (current) current_index = it->second;
				pending = Found{};
				break;
			}
			case ripgrep::Event::Type::Match:
			case ripgrep::Event::Type::Context:
				if (current && e.line_number > 0) {
					const size_t at = static_cast<size_t>(e.line_number - 1);
					if (e.type == ripgrep::Event::Type::Match) {
						current->hits.push_back(at);
						++total;
					}
					current->lines[at] = text();
				}
				break;
			case ripgrep::Event::Type::End:
				if (current && !current->hits.empty()) found[current_index] = std::move(pending);
				current = nullptr;
				break;
			default: break;
			}
			return total < kCountMax;
		});
		if (r.outcome == ripgrep::Outcome::Cancelled) break;
		if (r.outcome == ripgrep::Outcome::RegexError || r.outcome == ripgrep::Outcome::Failed) return std::nullopt;
	}
	Output o;
	o.searched = paths.size() - leftover.size();
	for (auto& [index, f] : found) {
		std::sort(f.hits.begin(), f.hits.end());
		add_file(o, files[index], f.hits, [&](size_t i) -> std::optional<std::string_view> {
			if (const auto it = f.lines.find(i); it != f.lines.end()) return std::string_view(it->second);
			return std::nullopt;
		}, context, max_results, query.max_chars);
	}
	std::string data;
	for (const std::string& path : leftover) {
		if ((cancelled && cancelled->load()) || o.total >= kCountMax) break;
		search_file(o, files[by_path[path]], matcher, query, context, max_results, data);
	}
	return summary(o, query, under);
}

} // namespace

std::string grep(const std::vector<File>& files, const Query& query, const std::atomic<bool>* cancelled) {
	if (query.text.empty()) return "search needs a query.";
	SearchOptions options;
	options.regex = query.regex;
	options.match_case = query.match_case;
	const Matcher matcher(query.text, options);
	if (!matcher.valid()) return matcher.bad_regex() ? "Bad regular expression: " + query.text : "search needs a query.";
	const GlobList glob(query.glob);
	const std::string under = scope::normalize(query.under);
	const int context = std::clamp(query.context, 0, 10);
	const size_t max_results = std::clamp<size_t>(query.max_results, 1, 1000);
	if (!query.rg.empty() && !query.roots.empty()) {
		if (std::optional<std::string> out = grep_rg(files, query, cancelled, matcher, glob, under, context, max_results)) return *out;
	}

	Output o;
	std::string data;
	for (const File& f : files) {
		if (cancelled && cancelled->load()) break;
		if (o.total >= kCountMax) break;
		if (!wanted(f, under, glob)) continue;
		search_file(o, f, matcher, query, context, max_results, data);
	}
	return summary(o, query, under);
}

std::string find_files(const std::vector<File>& files, std::string_view query, size_t max_results, std::string_view under_raw, size_t max_chars) {
	const fuzzy::Pattern pattern(query, fuzzy::Scheme::Path);
	if (pattern.empty()) return "find_files needs a query (part of a file name or path).";
	const std::string under = scope::normalize(under_raw);
	std::vector<fuzzy::Hit> hits;
	for (size_t i = 0; i < files.size(); ++i) {
		const File& f = files[i];
		if (!under.empty() && !scope::is_under(f.index_path, under)) continue;
		if (const auto hit = pattern.hit(f.index_path, static_cast<uint32_t>(i))) hits.push_back(*hit);
	}
	if (hits.empty()) return std::format("No file of the workspace's index matches {}.", query);
	const size_t total = hits.size();
	fuzzy::keep_best(hits, std::clamp<size_t>(max_results, 1, 1000));
	const size_t keep = hits.size();
	std::string out;
	size_t shown = 0;
	for (size_t k = 0; k < keep; ++k) {
		const std::string& line = files[hits[k].index].shown;
		if (out.size() + line.size() + 1 > max_chars) break;
		out += line + "\n";
		++shown;
	}
	std::string head = std::format("{} file{} match{}", total, total == 1 ? "" : "s", total == 1 ? "es" : "");
	if (shown < total) head += std::format(", the best {} shown; {} more, narrow the query.", shown, total - shown);
	return head + "\n" + out;
}

} // namespace ed::index_search
