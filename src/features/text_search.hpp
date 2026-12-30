// Text search shared by the Ctrl+F overlay, Search in Files and the remote server: the matcher
// (plain / whole word / regex, one line at a time), include / exclude globs, and the walk of a
// folder tree that searches every text file in it. Pure code (no Raven): the remote server
// (src/remote/server) runs the same search next to the files.
#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <regex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ed {

struct SearchOptions {
	bool match_case = false;
	bool whole_word = false;
	bool regex = false;
};

// One query compiled once, matched line by line (no match spans a line break).
// Shared by the Ctrl+F overlay and search in files.
class Matcher {
public:
	struct Hit {
		int column = 0; // bytes
		int length = 0;
	};

	Matcher() = default;
	Matcher(std::string_view query, SearchOptions options);

	bool valid() const { return valid_; } // false: empty query or a bad regex
	bool bad_regex() const { return bad_regex_; }
	// every match of one line, left to right, not overlapping
	void find(std::string_view line, std::vector<Hit>& hits) const;
	bool contains(std::string_view line) const;
	// the replacement of one match ("$1" works in regex mode)
	std::string replacement(std::string_view matched, std::string_view replace) const;
	// the whole text with every match replaced; `count` gets the number of replacements
	std::string replace_all(std::string_view text, std::string_view replace, int& count) const;

private:
	static bool is_word(char c);
	bool word_ok(std::string_view line, size_t at, size_t length) const;

	std::string needle_; // lowercased when case-insensitive
	SearchOptions options_{};
	std::optional<std::regex> regex_;
	bool valid_ = false;
	bool bad_regex_ = false;
};

// "*.c, src/**, !build" style lists: a pattern without '/' matches the file name,
// one with '/' the relative path; "**" crosses folders, "*" and "?" do not.
class GlobList {
public:
	explicit GlobList(std::string_view text = {});
	bool empty() const { return patterns_.empty(); }
	bool matches(std::string_view relative_path) const;
	static bool match(std::string_view pattern, std::string_view text);

private:
	std::vector<std::string> patterns_;
};

namespace text_search {

constexpr size_t kMaxHitsPerFile = 1000;
constexpr size_t kPreviewLength = 160;

struct Hit {
	int line = 0, column = 0, length = 0;
	std::string preview;
};
struct FileHits {
	std::string path; // relative to the searched root, '/' separators
	std::vector<Hit> hits;
};

// a NUL in the first 8 KiB
bool looks_binary(std::string_view data);
// the line around a match, its indentation dropped, never cutting a UTF-8 character
std::string preview_of(std::string_view line, int column);
// every match of a text, at most `max_hits` (lines split on \n, a \r before it dropped)
std::vector<Hit> search(std::string_view text, const Matcher& matcher, size_t max_hits = kMaxHitsPerFile);

struct TreeQuery {
	std::filesystem::path root;
	Matcher matcher;
	GlobList include, exclude;
	std::uintmax_t max_file_size = 0; // 0: no limit
	size_t max_hits = 20000;
	bool no_links = false; // linked files left out too (plugins: a link may lead out of the root)
	// relative path -> the text to search instead of the file (modified open documents)
	std::unordered_map<std::string, std::string> overrides;
	std::function<bool(std::string_view folder_name)> skip_dir;
};
struct TreeSummary {
	size_t files = 0, hits = 0;
	bool limited = false, cancelled = false;
};
// Walks the root (folders the query skips are not descended, symlinked folders not followed) and
// searches each text file; files with hits go to `emit` in batches (~every 60 ms or 32 files).
TreeSummary search_tree(const TreeQuery& query, const std::atomic<bool>& cancelled,
	const std::function<void(std::vector<FileHits>&&)>& emit);

} // namespace text_search
} // namespace ed
