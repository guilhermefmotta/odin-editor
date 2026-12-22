// Benchmark and filter for core/fuzzy (not a test: run it by hand).
//   bench_fuzzy bench [count]           quick open's matching over `count` synthetic paths (default 300000):
//                                       the scorer before (the palette's greedy one) and core/fuzzy
//   bench_fuzzy filter QUERY [path|default] < lines
//                                       the ranked matches, as `fzf --filter=QUERY --scheme=...` prints them
#include "core/fuzzy.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace fz = ed::fuzzy;

// --- the scorer before core/fuzzy (src/features/palette.cpp), for the comparison -----------------
char lower(char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); }
bool is_separator(char c) { return c == '/' || c == '\\' || c == '_' || c == '-' || c == '.' || c == ' ' || c == ':'; }

int old_fuzzy_score(std::string_view query, std::string_view candidate, std::vector<int>* positions = nullptr) {
	if (query.empty()) return 0;
	if (positions) positions->clear();
	// quick reject: every query character must appear in order
	{
		size_t qi = 0;
		for (size_t i = 0; i < candidate.size() && qi < query.size(); ++i) {
			if (lower(candidate[i]) == lower(query[qi])) ++qi;
		}
		if (qi < query.size()) return -1;
	}
	// greedy, preferring word starts: for each query character, take the first
	// word-start occurrence before the next plain one when it is close
	int score = 0;
	int previous = -2;
	int first = -1;
	size_t qi = 0;
	for (size_t i = 0; i < candidate.size() && qi < query.size(); ++i) {
		const char c = candidate[i];
		if (lower(c) != lower(query[qi])) continue;
		const bool word_start = i == 0 || is_separator(candidate[i - 1]) ||
			(std::islower(static_cast<unsigned char>(candidate[i - 1])) && std::isupper(static_cast<unsigned char>(c)));
		const bool consecutive = static_cast<int>(i) == previous + 1;
		if (!word_start && !consecutive) {
			// a word start for the same character a little further gives a better match
			size_t look = i + 1;
			bool better = false;
			for (; look < candidate.size() && look < i + 24; ++look) {
				if (lower(candidate[look]) == lower(query[qi]) && is_separator(candidate[look - 1])) {
					better = true;
					break;
				}
			}
			if (better) continue;
		}
		int s = 16;
		if (consecutive) s += 24;
		if (word_start) s += 28;
		if (c == query[qi]) s += 2; // same case
		if (previous >= 0 && !consecutive) s -= std::min(12, static_cast<int>(i) - previous - 1);
		score += s;
		if (first < 0) first = static_cast<int>(i);
		if (positions) positions->push_back(static_cast<int>(i));
		previous = static_cast<int>(i);
		++qi;
	}
	if (qi < query.size()) {
		// the word-start preference skipped too far; fall back to plain greedy
		score = 0;
		previous = -2;
		qi = 0;
		if (positions) positions->clear();
		for (size_t i = 0; i < candidate.size() && qi < query.size(); ++i) {
			if (lower(candidate[i]) != lower(query[qi])) continue;
			score += static_cast<int>(i) == previous + 1 ? 40 : 16;
			if (positions) positions->push_back(static_cast<int>(i));
			previous = static_cast<int>(i);
			++qi;
		}
	}
	// shorter candidates and early matches win ties
	score -= static_cast<int>(candidate.size()) / 8;
	if (first > 0) score -= std::min(first, 15);
	return score;
}


// quick open before: the whole path, the file name worth more (+60)
std::vector<uint32_t> rank_old(const std::vector<std::string>& paths, const std::string& query, size_t limit, size_t& total) {
	struct Hit {
		int score;
		uint32_t index;
	};
	std::vector<Hit> hits;
	for (uint32_t i = 0; i < paths.size(); ++i) {
		const std::string& path = paths[i];
		int score = old_fuzzy_score(query, path);
		if (score < 0) continue;
		const size_t slash = path.rfind('/');
		const std::string_view base = slash == std::string::npos ? std::string_view(path) : std::string_view(path).substr(slash + 1);
		if (const int b = old_fuzzy_score(query, base); b >= 0) score = std::max(score, b + 60);
		hits.push_back({ score, i });
	}
	total = hits.size();
	const size_t keep = std::min(hits.size(), limit);
	std::partial_sort(hits.begin(), hits.begin() + static_cast<std::ptrdiff_t>(keep), hits.end(), [&](const Hit& a, const Hit& b) {
		if (a.score != b.score) return a.score > b.score;
		return paths[a.index].size() < paths[b.index].size();
	});
	std::vector<uint32_t> out;
	for (size_t k = 0; k < keep; ++k) out.push_back(hits[k].index);
	return out;
}

std::vector<uint32_t> rank_new(const std::vector<std::string>& paths, const std::string& query, size_t limit, size_t& total) {
	const fz::Pattern pattern(query, fz::Scheme::Path);
	std::vector<fz::Hit> hits;
	for (uint32_t i = 0; i < paths.size(); ++i) {
		if (auto h = pattern.hit(paths[i], i)) hits.push_back(*h);
	}
	total = hits.size();
	fz::keep_best(hits, limit);
	std::vector<uint32_t> out;
	for (const fz::Hit& h : hits) out.push_back(h.index);
	return out;
}

std::vector<std::string> synthetic(size_t count) {
	static const char* const dirs[] = { "src", "lib", "app", "core", "session", "workspace", "features", "engine", "editor", "tests", "docs",
		"third_party", "include", "internal", "pkg", "cmd", "api", "server", "client", "ui", "components", "utils", "models", "views",
		"controllers", "services", "node_modules", "vendor", "build", "assets", "styles", "scripts", "config", "platform", "net", "db" };
	static const char* const words[] = { "agent", "view", "main", "index", "config", "parser", "render", "server", "client", "handler",
		"util", "list", "cache", "reader", "writer", "session", "workspace", "palette", "picker", "mention", "resume", "search", "file",
		"tree", "node", "token", "model", "store", "event", "queue", "worker", "pool", "thread", "socket", "stream", "buffer", "editor",
		"window", "panel", "theme", "color", "font", "layout", "widget", "button", "input", "output", "logger", "error", "status" };
	static const char* const exts[] = { ".cpp", ".hpp", ".c", ".h", ".go", ".rs", ".ts", ".tsx", ".js", ".py", ".md", ".json", ".xml", ".txt" };
	uint32_t seed = 42;
	auto next = [&](size_t n) {
		seed = seed * 1664525u + 1013904223u;
		return static_cast<size_t>((seed >> 8) % static_cast<uint32_t>(n));
	};
	std::vector<std::string> out;
	out.reserve(count);
	for (size_t i = 0; i < count; ++i) {
		std::string s;
		const size_t depth = 1 + next(6);
		for (size_t d = 0; d < depth; ++d) {
			s += dirs[next(std::size(dirs))];
			s += '/';
		}
		s += words[next(std::size(words))];
		if (next(2)) {
			s += next(3) ? '_' : '-';
			s += words[next(std::size(words))];
		}
		if (next(4) == 0) s += std::to_string(next(100));
		s += exts[next(std::size(exts))];
		out.push_back(std::move(s));
	}
	return out;
}

int bench(size_t count) {
	const std::vector<std::string> paths = synthetic(count);
	size_t bytes = 0;
	for (const auto& p : paths) bytes += p.size();
	std::printf("%zu paths, %.1f MB\n", paths.size(), static_cast<double>(bytes) / 1e6);
	const char* queries[] = { "a", "ag", "agv", "agview", "agent view", "wscpp", "sessionpicker", "srcmainc", "zzzq", "featpalette.cpp", "x" };
	std::printf("%-18s %10s %10s %12s %12s\n", "query", "matches", "(before)", "before ms", "fuzzy ms");
	for (const char* q : queries) {
		auto time = [&](auto&& fn, size_t& total) {
			double best = 1e30;
			for (int r = 0; r < 5; ++r) {
				const auto t0 = std::chrono::steady_clock::now();
				fn(total);
				const auto t1 = std::chrono::steady_clock::now();
				best = std::min(best, std::chrono::duration<double, std::milli>(t1 - t0).count());
			}
			return best;
		};
		size_t total_old = 0, total_new = 0;
		std::string query_old;
		for (const char* c = q; *c; ++c) {
			if (*c != ' ') query_old += *c; // the palette dropped spaces
		}
		const double t_old = time([&](size_t& t) { rank_old(paths, query_old, 200, t); }, total_old);
		const double t_new = time([&](size_t& t) { rank_new(paths, q, 200, t); }, total_new);
		std::printf("%-18s %10zu %10zu %12.2f %12.2f\n", q, total_new, total_old, t_old, t_new);
	}
	return 0;
}

int filter(const std::string& query, fz::Scheme scheme) {
	std::vector<std::string> lines;
	std::string line;
	while (std::getline(std::cin, line)) lines.push_back(line);
	const fz::Pattern pattern(query, scheme);
	std::vector<fz::Hit> hits;
	for (uint32_t i = 0; i < lines.size(); ++i) {
		if (auto h = pattern.hit(lines[i], i)) hits.push_back(*h);
	}
	std::stable_sort(hits.begin(), hits.end(), fz::better);
	for (const fz::Hit& h : hits) std::printf("%s\n", lines[h.index].c_str());
	return 0;
}

} // namespace

int main(int argc, char** argv) {
	if (argc >= 2 && std::strcmp(argv[1], "bench") == 0) return bench(argc >= 3 ? static_cast<size_t>(std::atol(argv[2])) : 300000);
	if (argc >= 3 && std::strcmp(argv[1], "filter") == 0) {
		const fz::Scheme scheme = argc >= 4 && std::strcmp(argv[3], "default") == 0 ? fz::Scheme::Default : fz::Scheme::Path;
		return filter(argv[2], scheme);
	}
	std::fprintf(stderr, "usage: bench_fuzzy bench [count] | bench_fuzzy filter QUERY [path|default] < lines\n");
	return 2;
}
