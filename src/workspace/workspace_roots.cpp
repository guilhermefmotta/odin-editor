#include "workspace/workspace_roots.hpp"

#include "core/files.hpp"
#include "core/json.hpp"

#include <algorithm>
#include <cctype>
#include <format>

namespace ed {

namespace {

const fs::path kNone;

// "/a/b" inside "/a": true; "/ab" inside "/a": false
bool inside(const std::string& path, const std::string& root) {
	if (path.size() < root.size()) return false;
#if defined(_WIN32) || defined(__APPLE__)
	const bool same = std::equal(root.begin(), root.end(), path.begin(), [](char a, char b) {
		return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
	});
#else
	const bool same = path.compare(0, root.size(), root) == 0;
#endif
	return same && (path.size() == root.size() || path[root.size()] == '/' || (!root.empty() && root.back() == '/'));
}

} // namespace

WorkspaceRoots::WorkspaceRoots(const std::vector<fs::path>& folders, const std::vector<std::string>& names) {
	for (size_t i = 0; i < folders.size(); ++i) {
		const fs::path path = folders[i].lexically_normal();
		const std::string g = files::generic(path);
		if (std::any_of(roots_.begin(), roots_.end(), [&](const WorkspaceRoot& r) { return files::same_path(r.path, path); })) continue;
		std::string base = i < names.size() && !names[i].empty() ? names[i] : path.filename().string();
		if (base.empty()) base = g; // "/" or "C:/"
		std::replace(base.begin(), base.end(), '/', '_');
		std::string name = base;
		for (int n = 2; std::any_of(roots_.begin(), roots_.end(), [&](const WorkspaceRoot& r) { return r.name == name; }); ++n)
			name = std::format("{} ({})", base, n);
		roots_.push_back({ fs::path(g), name });
	}
}

void WorkspaceRoots::mark_linked(size_t index, bool worktree, std::string note) {
	if (index >= roots_.size()) return;
	roots_[index].linked = true;
	roots_[index].worktree = worktree;
	roots_[index].note = std::move(note);
}

const fs::path& WorkspaceRoots::primary() const { return roots_.empty() ? kNone : roots_.front().path; }

int WorkspaceRoots::root_of(const fs::path& path) const {
	const std::string p = files::generic(path);
	int best = -1;
	size_t best_length = 0;
	for (size_t i = 0; i < roots_.size(); ++i) {
		const std::string r = files::generic(roots_[i].path);
		if (inside(p, r) && (best < 0 || r.size() > best_length)) {
			best = static_cast<int>(i);
			best_length = r.size();
		}
	}
	return best;
}

std::string WorkspaceRoots::relative(const fs::path& path) const {
	if (roots_.empty()) return files::generic(path);
	if (!multi()) return files::relative_to(path, roots_.front().path);
	const int root = root_of(path);
	if (root < 0) return files::generic(path);
	const WorkspaceRoot& r = roots_[static_cast<size_t>(root)];
	const std::string rel = files::relative_to(path, r.path);
	return rel == files::generic(path) ? r.name : r.name + "/" + rel;
}

fs::path WorkspaceRoots::absolute(std::string_view shown) const {
	if (roots_.empty()) return fs::path(std::string(shown));
	if (!multi()) return roots_.front().path / fs::path(std::string(shown));
	const size_t slash = shown.find('/');
	const std::string_view head = shown.substr(0, slash);
	for (const WorkspaceRoot& r : roots_) {
		if (r.name != head) continue;
		return slash == std::string_view::npos ? r.path : r.path / fs::path(std::string(shown.substr(slash + 1)));
	}
	// an absolute path, or one shown before the roots changed
	const fs::path direct(std::string{ shown });
	return direct.is_absolute() ? direct : roots_.front().path / direct;
}

bool WorkspaceRoots::operator==(const WorkspaceRoots& other) const {
	if (roots_.size() != other.roots_.size()) return false;
	for (size_t i = 0; i < roots_.size(); ++i) {
		if (!files::same_path(roots_[i].path, other.roots_[i].path) || roots_[i].name != other.roots_[i].name) return false;
	}
	return true;
}

// ---------------------------------------------------------------------------

bool WorkspaceFile::is_workspace_file(const fs::path& path) { return path.extension() == kExtension; }

std::optional<WorkspaceFile> WorkspaceFile::parse(std::string_view text, const fs::path& base) {
	const std::optional<Json> json = Json::parse(text);
	if (!json || !json->is_object() || !(*json)["folders"].is_array()) return std::nullopt;
	WorkspaceFile out;
	for (const Json& f : (*json)["folders"].items()) {
		const std::string p = f.is_string() ? f.as_string() : f["path"].as_string();
		if (p.empty()) continue;
		fs::path path(p);
		if (path.is_relative()) path = base / path;
		out.folders.push_back(path.lexically_normal());
		out.names.push_back(f.is_object() ? f["name"].as_string() : std::string());
	}
	if (out.folders.empty()) return std::nullopt;
	return out;
}

std::optional<WorkspaceFile> WorkspaceFile::load(const fs::path& file) {
	std::string text;
	if (!files::read(file, text)) return std::nullopt;
	return parse(text, file.parent_path());
}

std::string WorkspaceFile::to_text(const fs::path& base) const {
	Json folders_json = Json::array();
	for (size_t i = 0; i < folders.size(); ++i) {
		std::string p = files::relative_to(folders[i], base);
		if (p == files::generic(folders[i])) {
			// outside the file's folder: "../web" when on the same drive, else absolute
			std::error_code error;
			const fs::path rel = fs::relative(folders[i], base, error);
			p = !error && !rel.empty() ? files::generic(rel) : files::generic(folders[i]);
		}
		if (p.empty() || files::same_path(folders[i], base)) p = ".";
		Json entry = Json::object({ { "path", p } });
		if (i < names.size() && !names[i].empty()) entry.set("name", names[i]);
		folders_json.push(std::move(entry));
	}
	return Json::object({ { "folders", folders_json } }).dump() + "\n";
}

bool WorkspaceFile::save(const fs::path& file) const { return files::write(file, to_text(file.parent_path())); }

} // namespace ed
