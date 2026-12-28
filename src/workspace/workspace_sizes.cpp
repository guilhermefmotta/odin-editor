#include "workspace/workspace_sizes.hpp"

#include "core/files.hpp"
#include "workspace/workspace_list.hpp"

#include <algorithm>
#include <cstdio>
#include <set>

namespace ed::wssize {

namespace {

std::string trim(std::string s) {
	while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ' || s.back() == '\t')) s.pop_back();
	size_t a = 0;
	while (a < s.size() && (s[a] == ' ' || s[a] == '\t')) ++a;
	return s.substr(a);
}

// a path a git file names, relative to the folder holding that file
fs::path resolve(const fs::path& base, const std::string& text) {
	const fs::path p(text);
	return (p.is_absolute() ? p : base / p).lexically_normal();
}

void add_worktrees(const fs::path& git_dir, std::set<std::string>& seen, std::vector<std::string>& out) {
	for (std::string& w : linked_worktrees(git_dir))
		if (seen.insert(w).second) out.push_back(std::move(w));
}

} // namespace

DirSize scan(const fs::path& root, const std::atomic<bool>& cancel, const std::function<void(uint64_t)>& progress) {
	DirSize out;
	std::error_code ec;
	const fs::file_status rs = fs::symlink_status(root, ec);
	if (ec || !fs::is_directory(rs)) {
		if (!ec && fs::is_regular_file(rs)) {
			out.bytes = fs::file_size(root, ec);
			if (ec) out.bytes = 0;
			out.files = 1;
		}
		return out;
	}
	std::set<std::string> seen_worktrees;
	// the root's own repository (the root a repository, or a folder inside one)
	if (const auto g = git_dir_of(root)) add_worktrees(*g, seen_worktrees, out.worktrees);

	struct Pending {
		fs::path dir;
		int top; // the index in `top` of the root's entry it is under
	};
	std::vector<Item> top;
	std::vector<Pending> stack;
	uint64_t steps = 0;
	auto tick = [&] {
		if (++steps % 2048 == 0 && progress) progress(out.bytes);
	};
	auto visit = [&](const fs::directory_entry& entry, int top_index) {
		std::error_code e;
		const fs::file_status st = entry.symlink_status(e);
		if (e) return;
		if (fs::is_symlink(st)) return; // not followed, not counted
		if (fs::is_directory(st)) {
			const fs::path& p = entry.path();
			if (p.filename() == ".git" && fs::is_directory(p / "worktrees", e)) add_worktrees(p, seen_worktrees, out.worktrees);
			stack.push_back({ p, top_index });
			return;
		}
		if (!fs::is_regular_file(st)) return;
		const uint64_t size = entry.file_size(e);
		if (e) return;
		out.bytes += size;
		++out.files;
		if (top_index >= 0) top[static_cast<size_t>(top_index)].bytes += size;
	};

	// the root's entries: each one a top-level item
	{
		fs::directory_iterator it(root, fs::directory_options::skip_permission_denied, ec);
		for (; !ec && it != fs::directory_iterator(); it.increment(ec)) {
			if (cancel.load(std::memory_order_relaxed)) {
				out.complete = false;
				break;
			}
			std::error_code e;
			const fs::file_status st = it->symlink_status(e);
			Item item;
			item.name = files::generic(it->path().filename());
			item.dir = !e && fs::is_directory(st);
			top.push_back(std::move(item));
			visit(*it, static_cast<int>(top.size()) - 1);
			tick();
		}
	}
	while (!stack.empty() && out.complete) {
		const Pending p = std::move(stack.back());
		stack.pop_back();
		std::error_code e;
		fs::directory_iterator it(p.dir, fs::directory_options::skip_permission_denied, e);
		for (; !e && it != fs::directory_iterator(); it.increment(e)) {
			if (cancel.load(std::memory_order_relaxed)) {
				out.complete = false;
				break;
			}
			visit(*it, p.top);
			tick();
		}
	}
	std::stable_sort(top.begin(), top.end(), [](const Item& a, const Item& b) { return a.bytes != b.bytes ? a.bytes > b.bytes : a.name < b.name; });
	if (top.size() > kMaxTop) top.resize(kMaxTop);
	out.top = std::move(top);
	std::sort(out.worktrees.begin(), out.worktrees.end());
	if (progress) progress(out.bytes);
	return out;
}

std::optional<fs::path> git_dir_of(const fs::path& folder) {
	std::error_code ec;
	fs::path p = folder.lexically_normal();
	for (int guard = 0; guard < 256 && !p.empty(); ++guard) {
		const fs::path dot = p / ".git";
		const fs::file_status st = fs::status(dot, ec);
		if (!ec && fs::is_directory(st)) return dot;
		if (!ec && fs::is_regular_file(st)) {
			std::string text;
			if (files::read(dot, text)) {
				text = trim(text);
				if (text.starts_with("gitdir:")) return resolve(p, trim(text.substr(7)));
			}
			return std::nullopt;
		}
		const fs::path parent = p.parent_path();
		if (parent == p) break;
		p = parent;
	}
	return std::nullopt;
}

fs::path common_dir(const fs::path& git_dir) {
	std::string text;
	if (files::read(git_dir / "commondir", text)) {
		text = trim(text);
		if (!text.empty()) return resolve(git_dir, text);
	}
	return git_dir;
}

std::vector<std::string> linked_worktrees(const fs::path& git_dir) {
	std::vector<std::string> out;
	const fs::path list = common_dir(git_dir) / "worktrees";
	std::error_code ec;
	fs::directory_iterator it(list, fs::directory_options::skip_permission_denied, ec);
	for (; !ec && it != fs::directory_iterator(); it.increment(ec)) {
		std::string text;
		if (!files::read(it->path() / "gitdir", text)) continue;
		text = trim(text);
		if (text.empty()) continue;
		const fs::path dot = resolve(it->path(), text); // "<worktree>/.git"
		const fs::path folder = dot.filename() == ".git" ? dot.parent_path() : dot;
		std::error_code e;
		if (!fs::is_directory(folder, e)) continue; // pruned, or on a drive not mounted
		out.push_back(wslist::normal(files::generic(folder)));
	}
	std::sort(out.begin(), out.end());
	out.erase(std::unique(out.begin(), out.end()), out.end());
	return out;
}

bool inside(std::string_view root, std::string_view path) { return wslist::path_in(root, path); }

std::vector<std::string> outermost(std::vector<std::string> paths) {
	std::sort(paths.begin(), paths.end(), [](const std::string& a, const std::string& b) { return a.size() != b.size() ? a.size() < b.size() : a < b; });
	std::vector<std::string> out;
	for (std::string& p : paths) {
		if (p.empty()) continue;
		bool covered = false;
		for (const std::string& o : out)
			if (wslist::path_in(o, p)) {
				covered = true;
				break;
			}
		if (!covered) out.push_back(std::move(p));
	}
	std::sort(out.begin(), out.end());
	return out;
}

std::string human(uint64_t bytes) {
	if (bytes < 1000) return std::to_string(bytes) + " B";
	static const char* units[] = { "KB", "MB", "GB", "TB", "PB" };
	double v = static_cast<double>(bytes) / 1000.0;
	size_t u = 0;
	while (v >= 999.95 && u + 1 < std::size(units)) {
		v /= 1000.0;
		++u;
	}
	char buf[32];
	if (v < 10.0) std::snprintf(buf, sizeof buf, "%.1f %s", v, units[u]);
	else std::snprintf(buf, sizeof buf, "%.0f %s", v, units[u]);
	return buf;
}

bool fresh(const DirSize& d, int64_t now_ms, int64_t max_age_ms) { return d.complete && d.at > 0 && now_ms - d.at <= max_age_ms && now_ms >= d.at; }

Json to_json(const Cache& cache) {
	Json dirs = Json::object();
	for (const auto& [path, d] : cache.dirs) {
		Json top = Json::array(), wts = Json::array();
		for (const Item& i : d.top) top.push(Json::object({ { "name", i.name }, { "bytes", static_cast<unsigned long long>(i.bytes) }, { "dir", i.dir } }));
		for (const std::string& w : d.worktrees) wts.push(Json(w));
		dirs.set(path, Json::object({ { "bytes", static_cast<unsigned long long>(d.bytes) }, { "files", static_cast<unsigned long long>(d.files) },
			{ "at", static_cast<long long>(d.at) }, { "complete", d.complete }, { "top", std::move(top) }, { "worktrees", std::move(wts) } }));
	}
	return Json::object({ { "version", 1 }, { "dirs", std::move(dirs) } });
}

std::optional<Cache> parse(std::string_view text) {
	const std::optional<Json> j = Json::parse(text);
	if (!j || !j->is_object() || !(*j)["dirs"].is_object()) return std::nullopt;
	Cache cache;
	for (const auto& [path, v] : (*j)["dirs"].members()) {
		if (!v.is_object() || path.empty()) continue;
		DirSize d;
		d.bytes = static_cast<uint64_t>(std::max(0.0, v["bytes"].as_number()));
		d.files = static_cast<uint64_t>(std::max(0.0, v["files"].as_number()));
		d.at = static_cast<int64_t>(v["at"].as_number());
		d.complete = v["complete"].as_bool(true);
		if (v["top"].is_array())
			for (const Json& i : v["top"].items()) {
				if (!i.is_object()) continue;
				d.top.push_back({ i["name"].as_string_or(""), static_cast<uint64_t>(std::max(0.0, i["bytes"].as_number())), i["dir"].as_bool() });
			}
		if (v["worktrees"].is_array())
			for (const Json& w : v["worktrees"].items())
				if (w.is_string()) d.worktrees.push_back(w.as_string());
		cache.dirs[path] = std::move(d);
	}
	return cache;
}

} // namespace ed::wssize
