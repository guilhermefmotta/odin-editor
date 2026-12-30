#include "workspace/file_index.hpp"

#include "core/files.hpp"
#include "core/path_key.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <deque>
#include <format>

namespace ed::file_index {

namespace {
constexpr std::string_view kSkipped[] = {
	".git", ".hg", ".svn", "node_modules", ".zig-cache", "zig-out", "target", "build", "dist",
	".cache", ".idea", ".vscode", "__pycache__", ".venv", "venv", ".gradle", "DerivedData",
};
} // namespace

bool skipped_dir(std::string_view name) {
	return std::find(std::begin(kSkipped), std::end(kSkipped), name) != std::end(kSkipped);
}

std::vector<std::string_view> skipped_dirs() { return { std::begin(kSkipped), std::end(kSkipped) }; }

namespace {

constexpr int kMaxDepth = 33;
// bumped when the cache format changes: an old file is then ignored
constexpr std::string_view kCacheHeader = "custom-editor-index 1\n";

} // namespace

size_t scan(const std::vector<ScanRoot>& roots, size_t max_entries, const std::function<bool(std::string_view)>& skip,
	const Emit& emit, double batch_seconds, size_t batch_entries) {
	return scan(roots, max_entries, skip, {}, emit, batch_seconds, batch_entries);
}

size_t scan(const std::vector<ScanRoot>& roots, size_t max_entries, const std::function<bool(std::string_view)>& skip,
	const std::function<bool(std::string_view)>& skip_path, const Emit& emit, double batch_seconds, size_t batch_entries) {
	using Clock = std::chrono::steady_clock;
	struct Folder {
		size_t root;          // index in roots
		std::string relative; // below the root, '/' separators
		int depth;
	};
	std::vector<IndexEntry> batch;
	size_t total = 0;
	auto last = Clock::now();
	bool stopped = false;
	auto push = [&](IndexEntry entry) {
		batch.push_back(std::move(entry));
		++total;
		if (batch.size() >= batch_entries ||
			std::chrono::duration<double>(Clock::now() - last).count() >= batch_seconds) {
			if (!emit(std::move(batch))) stopped = true;
			batch.clear();
			last = Clock::now();
		}
	};
	std::deque<Folder> queue;
	for (size_t i = 0; i < roots.size(); ++i) {
		if (!roots[i].root_entry.empty()) push({ roots[i].root_entry, true, 0, roots[i].root });
		// a root out of the search scope: its row, nothing inside
		if (skip_path && skip_path(roots[i].root_entry.empty() ? std::string_view(roots[i].prefix).substr(0, roots[i].prefix.empty() ? 0 : roots[i].prefix.size() - 1) : std::string_view(roots[i].root_entry))) continue;
		queue.push_back({ i, std::string(), roots[i].base_depth });
	}
	// level by level: every top-level entry before any deeper one
	while (!queue.empty() && !stopped && total < max_entries) {
		const Folder folder = std::move(queue.front());
		queue.pop_front();
		const ScanRoot& r = roots[folder.root];
		const fs::path dir = folder.relative.empty() ? r.path : r.path / fs::path(folder.relative);
		for (const auto& entry : files::list(dir)) {
			const std::string name = entry.path().filename().string();
			if (name == ".DS_Store") continue;
			std::error_code error;
			if (r.no_links && entry.is_symlink(error)) continue;
			const bool is_dir = entry.is_directory(error);
			if (!is_dir && name == ".git") continue; // a worktree's pointer to its repository
			std::string child = folder.relative.empty() ? name : folder.relative + "/" + name;
			std::string shown = r.prefix + child;
			if (is_dir && !skip(name) && folder.depth < kMaxDepth && (!skip_path || !skip_path(shown))) queue.push_back({ folder.root, child, folder.depth + 1 });
			push({ std::move(shown), is_dir, folder.depth, r.root });
			if (stopped || total >= max_entries) break;
		}
	}
	if (!stopped) emit(std::move(batch));
	return total;
}

fs::path cache_file(const fs::path& workspace_key) {
	const std::string key = files::generic(workspace_key);
	const fs::path dir = files::config_dir() / "index";
	const fs::path file = dir / (pathkey::stable_name(key) + ".txt");
	files::adopt_legacy(file, dir / std::format("{:016x}.txt", std::hash<std::string>{}(key))); // a std::hash name before
	return file;
}

// one line per entry: "d|f <depth> <root> <path>"
bool save(const fs::path& file, const std::vector<IndexEntry>& entries) {
	std::string out(kCacheHeader);
	out.reserve(entries.size() * 48);
	for (const IndexEntry& e : entries) {
		out += e.is_dir ? 'd' : 'f';
		out += ' ';
		out += std::to_string(e.depth);
		out += ' ';
		out += std::to_string(e.root);
		out += ' ';
		out += e.path;
		out += '\n';
	}
	std::error_code error;
	fs::create_directories(file.parent_path(), error);
	return files::write(file, out);
}

std::optional<std::vector<IndexEntry>> load(const fs::path& file) {
	std::string text;
	if (!files::read(file, text) || text.compare(0, kCacheHeader.size(), kCacheHeader) != 0) return std::nullopt;
	std::vector<IndexEntry> entries;
	entries.reserve(text.size() / 48);
	size_t at = kCacheHeader.size();
	while (at < text.size()) {
		size_t end = text.find('\n', at);
		if (end == std::string::npos) end = text.size();
		const std::string_view line(text.data() + at, end - at);
		at = end + 1;
		// "d 3 0 path"
		if (line.size() < 7 || (line[0] != 'd' && line[0] != 'f') || line[1] != ' ') return std::nullopt;
		const size_t s1 = line.find(' ', 2);
		const size_t s2 = s1 == std::string_view::npos ? s1 : line.find(' ', s1 + 1);
		if (s2 == std::string_view::npos) return std::nullopt;
		IndexEntry e;
		e.is_dir = line[0] == 'd';
		e.depth = std::atoi(std::string(line.substr(2, s1 - 2)).c_str());
		e.root = std::atoi(std::string(line.substr(s1 + 1, s2 - s1 - 1)).c_str());
		e.path = std::string(line.substr(s2 + 1));
		if (e.path.empty()) return std::nullopt;
		entries.push_back(std::move(e));
	}
	return entries;
}

} // namespace ed::file_index
