#include "workspace/workspace.hpp"

#include "app/editor_app.hpp"
#include "app/session.hpp"
#include "core/files.hpp"
#include "core/process.hpp"
#include "core/raven.hpp"
#include "editor/document_manager.hpp"
#include "editor/keymap.hpp"
#include "git/git.hpp"
#include "workspace/explorer.hpp"

#include <algorithm>
#include <cstdint>
#include <format>
#include <fstream>
#include <memory>
#include <optional>

namespace ed {

namespace {

constexpr std::string_view kSkipped[] = {
	".git", ".hg", ".svn", "node_modules", ".zig-cache", "zig-out", "target", "build", "dist",
	".cache", ".idea", ".vscode", "__pycache__", ".venv", "venv", ".gradle", "DerivedData",
};

// relative: below root ('/' separators); prefix: what the shown path starts with ("name/" with several roots)
void scan(const fs::path& root, const std::string& relative, const std::string& prefix, int depth, int root_index, std::vector<IndexEntry>& out) {
	if (depth > 33 || out.size() >= Workspace::kMaxEntries) return;
	for (const auto& entry : files::list(relative.empty() ? root : root / fs::path(relative))) {
		const std::string name = entry.path().filename().string();
		if (name == ".DS_Store") continue;
		std::error_code error;
		const bool is_dir = entry.is_directory(error);
		if (!is_dir && name == ".git") continue; // a worktree's pointer to its repository
		std::string child = relative.empty() ? name : relative + "/" + name;
		out.push_back({ prefix + child, is_dir, depth, root_index });
		if (out.size() >= Workspace::kMaxEntries) return;
		if (is_dir && !Workspace::skipped_dir(name)) scan(root, child, prefix, depth + 1, root_index, out);
	}
}

} // namespace

bool Workspace::skipped_dir(std::string_view name) {
	return std::find(std::begin(kSkipped), std::end(kSkipped), name) != std::end(kSkipped);
}

const fs::path& Workspace::current_root() const {
	if (const Document* doc = app_.docs().current(); doc && !doc->untitled()) {
		const int root = roots_.root_of(doc->path());
		if (root >= 0) return roots_.list()[static_cast<size_t>(root)].path;
	}
	return roots_.primary();
}

std::string Workspace::display_name() const {
	if (roots_.empty()) return "No folder";
	const size_t projects = roots_.size();
	if (!file_.empty()) {
		std::string name = file_.stem().string();
		return roots_.multi() ? std::format("{} ({} folders)", name, projects) : name;
	}
	return roots_.multi() ? std::format("{} +{}", roots_.list().front().name, projects - 1) : roots_.list().front().name;
}

void Workspace::reindex() {
	if (roots_.empty()) return;
	const int generation = ++generation_;
	indexing_ = true;
	// the projects Claude works in: absolute paths, root -1 (searched when their scope is on)
	std::vector<fs::path> extra = claude_roots_;
	run_async([this, generation, roots = roots_, extra = std::move(extra)] {
		auto result = std::make_shared<std::vector<IndexEntry>>();
		for (size_t i = 0; i < roots.size(); ++i) {
			const WorkspaceRoot& r = roots.list()[i];
			if (roots.multi()) {
				// one top-level folder per root, named as the root
				result->push_back({ r.name, true, 0, static_cast<int>(i) });
				scan(r.path, "", r.name + "/", 1, static_cast<int>(i), *result);
			} else {
				scan(r.path, "", "", 0, 0, *result);
			}
		}
		for (const fs::path& root : extra) scan(root, "", files::generic(root) + "/", 0, -1, *result);
		post_ui([this, generation, result] {
			if (generation != generation_) return; // a newer scan replaced it
			entries_ = std::move(*result);
			rebuild_files();
			indexing_ = false;
			for (auto& listener : listeners_) listener();
			app_.status("Indexed {} files.", files_.size());
		});
	});
}

void Workspace::set_claude_roots(std::vector<fs::path> roots) {
	std::sort(roots.begin(), roots.end());
	roots.erase(std::unique(roots.begin(), roots.end()), roots.end());
	if (roots == claude_roots_) return;
	claude_roots_ = std::move(roots);
	reindex();
}

void Workspace::rebuild_files() {
	files_.clear();
	files_.reserve(entries_.size());
	const bool folders = searched(Scope::Folders), claude = searched(Scope::Claude);
	for (const auto& e : entries_) {
		if (!e.is_dir && (e.root >= 0 ? folders : claude)) files_.push_back(&e);
	}
}

void Workspace::set_searched(Scope scope, bool included) {
	bool& flag = searched_[static_cast<size_t>(scope)];
	if (flag == included) return;
	flag = included;
	rebuild_files(); // no rescan: the index has every scope
}

bool Workspace::searches_anything() const {
	return std::any_of(searched_.begin(), searched_.end(), [](bool b) { return b; });
}

void Workspace::open_folder(const fs::path& path) {
	if (WorkspaceFile::is_workspace_file(path)) {
		open_workspace_file(path);
		return;
	}
	std::error_code error;
	const fs::path absolute = fs::weakly_canonical(path, error);
	if (error || !fs::is_directory(absolute, error)) {
		app_.status("Not a folder: {}", files::generic(path));
		return;
	}
	set_roots(WorkspaceRoots({ absolute }), {}, true);
}

void Workspace::open_workspace_file(const fs::path& file) {
	std::error_code error;
	const fs::path absolute = fs::weakly_canonical(file, error);
	const std::optional<WorkspaceFile> ws = WorkspaceFile::load(absolute);
	if (!ws) {
		app_.status("Cannot read the workspace file {}", files::generic(file));
		return;
	}
	std::vector<fs::path> folders;
	std::vector<std::string> names;
	for (size_t i = 0; i < ws->folders.size(); ++i) {
		const fs::path f = fs::weakly_canonical(ws->folders[i], error);
		if (fs::is_directory(f, error)) {
			folders.push_back(f);
			names.push_back(ws->names[i]);
		} else {
			app_.status("Workspace folder not found: {}", files::generic(ws->folders[i]));
		}
	}
	if (folders.empty()) return;
	set_roots(WorkspaceRoots(folders, names), absolute, true);
}

void Workspace::add_folder(const fs::path& path) {
	std::error_code error;
	const fs::path absolute = fs::weakly_canonical(path, error);
	if (error || !fs::is_directory(absolute, error)) {
		app_.status("Not a folder: {}", files::generic(path));
		return;
	}
	if (roots_.empty()) {
		open_folder(absolute);
		return;
	}
	std::vector<fs::path> folders;
	std::vector<std::string> names;
	for (const WorkspaceRoot& r : roots_.list()) {
		folders.push_back(r.path);
		names.push_back(r.name);
	}
	folders.push_back(absolute);
	WorkspaceRoots next(folders, names);
	if (next.size() == roots_.size()) {
		app_.status("{} is already in the workspace", files::generic(absolute));
		return;
	}
	set_roots(std::move(next), file_, false);
	if (!file_.empty()) save_workspace_as(file_);
	else app_.status("Added {}. The workspace has {} folders: \"Save Workspace As...\" keeps them in a .ced-workspace file.",
		absolute.filename().string(), roots_.size());
}

void Workspace::remove_folder(size_t index) {
	if (index >= roots_.size() || roots_.size() < 2) return;
	std::vector<fs::path> folders;
	std::vector<std::string> names;
	for (size_t i = 0; i < roots_.size(); ++i) {
		if (i == index) continue;
		folders.push_back(roots_.list()[i].path);
		names.push_back(roots_.list()[i].name);
	}
	if (folders.empty()) return; // the last folder of the workspace stays
	set_roots(WorkspaceRoots(folders, names), file_, false);
	if (!file_.empty()) save_workspace_as(file_);
}

bool Workspace::save_workspace_as(const fs::path& file) {
	if (roots_.empty()) return false;
	fs::path target = file;
	if (!WorkspaceFile::is_workspace_file(target)) target += WorkspaceFile::kExtension;
	WorkspaceFile out;
	for (const WorkspaceRoot& r : roots_.list()) {
		out.folders.push_back(r.path);
		out.names.push_back(r.name == r.path.filename().string() ? std::string() : r.name);
	}
	if (!out.save(target)) {
		app_.status("Cannot write {}", files::generic(target));
		return false;
	}
	const bool renamed = !files::same_path(file_, target);
	file_ = target;
	if (renamed) app_.status("Saved the workspace as {}", files::generic(target));
	touch_recent(target);
	app_.refresh_chrome();
	return true;
}

void Workspace::set_roots(WorkspaceRoots roots, fs::path file, bool switching) {
	const fs::path old_key = key();
	const bool project_change = switching && (roots_.empty() || !(roots == roots_) || !files::same_path(file, file_));
	if (project_change) {
		// Claude's projects belong to the workspace being left (its session brings them back)
		claude_roots_.clear();
		searched_ = { true, false }; // the new workspace's come back with its tabs
	}
	if (project_change && !roots_.empty()) {
		// the tabs of the workspace being left are kept for when it is opened again
		app_.session().save_tabs(old_key);
		if (!app_.docs().close_all()) return; // unsaved work, and the user cancelled
	}
	roots_ = std::move(roots);
	file_ = std::move(file);
	// the workspace's own editor.toml (of its first folder) goes over the user's
	std::error_code error;
	if (fs::exists(folder() / "editor.toml", error)) {
		app_.config().load_file(folder() / "editor.toml");
		app_.docs().apply_options();
		app_.keymap().set_mode(app_.config().keymap);
	}
	++generation_; // a scan of the old roots is dropped
	entries_.clear();
	files_.clear();
	app_.explorer().rebuild();
	reindex();
	for (auto& listener : changed_listeners_) listener(project_change);
	if (project_change) app_.session().restore_tabs(key());
	app_.refresh_chrome();
	app_.status("Opened {}", display_name());
}

// ---------------------------------------------------------------------------
//  Recent files, most recent first, in the config folder
// ---------------------------------------------------------------------------

void Workspace::load_recents() {
	std::ifstream file(files::config_dir() / "recents.txt");
	std::string line;
	while (recents_.size() < kMaxRecents && std::getline(file, line)) {
		if (!line.empty() && line.back() == '\r') line.pop_back();
		if (!line.empty()) recents_.push_back(line);
	}
}

void Workspace::save_recents() const {
	std::string text;
	for (const auto& r : recents_) text += r + '\n';
	files::write(files::config_dir() / "recents.txt", text);
}

void Workspace::touch_recent(const fs::path& path) {
	const std::string p = files::generic(path);
	std::erase(recents_, p);
	recents_.insert(recents_.begin(), p);
	if (recents_.size() > kMaxRecents) recents_.resize(kMaxRecents);
	save_recents();
}

// Ctrl+Tab in the Odin editor: the previous file, like Alt+Tab
void Workspace::switch_to_recent() {
	const Document* current = app_.docs().current();
	std::error_code error;
	for (const auto& r : recents_) {
		if (current && !current->untitled() && files::same_path(current->path(), r)) continue;
		if (fs::exists(r, error)) {
			app_.docs().open(r);
			return;
		}
	}
}

void Workspace::init() {
	load_recents();
	auto& c = app_.commands();
	c.add("workspace.recent", "Open Recent File (not open in a tab)", "", [this] { switch_to_recent(); });
	c.add("workspace.reindex", "Reindex Workspace Files", "", [this] { reindex(); });
	c.add("file.open_folder", "Open Workspace Folder...", "Mod+Shift+K", [this] { choose_folder(); });
	c.add("workspace.open_file", "Open Workspace File...", "", [this] {
		ask_path(Ask::OpenFile, "Open a .ced-workspace file", [this](fs::path p) { open_workspace_file(p); });
	});
	c.add("workspace.add_folder", "Add Folder to Workspace...", "", [this] {
		ask_path(Ask::Folder, "Add a folder to the workspace", [this](fs::path p) { add_folder(p); });
	});
	c.add("workspace.remove_folder", "Remove Folder from Workspace...", "", [this] {
		if (!roots_.multi()) {
			app_.status("The workspace has one folder.");
			return;
		}
		if (menu_ != R_INVALID_ID) Rwidget_destroy(menu_);
		menu_ = Rwidget_create(R_WIDGET_MENU);
		for (size_t i = 0; i < roots_.size(); ++i) {
			const Rid item = Rmenu_add_item(menu_, std::format("{}   {}", roots_.list()[i].name, files::generic(roots_.list()[i].path)).c_str());
			Rwidget_set_user_handle(item, reinterpret_cast<void*>(static_cast<uintptr_t>(i + 1)));
			Rmenu_item_set_clicked_callback(item, [](Rid item, void* user_data) {
				auto* self = static_cast<Workspace*>(user_data);
				const size_t index = reinterpret_cast<uintptr_t>(Rwidget_get_user_handle(item)) - 1;
				post_ui([self, index] { self->remove_folder(index); });
			}, this);
		}
		int width = 0, height = 0;
		Rwindow_get_size(app_.window(), &width, &height);
		Rmenu_open(menu_, app_.window(), static_cast<float>(width) * 0.5f - 220.0f, 120.0f);
	});
	c.add("workspace.save_as", "Save Workspace As...", "", [this] {
		if (roots_.empty()) return;
		ask_path(Ask::SaveFile, "Save the workspace", [this](fs::path p) { save_workspace_as(p); });
	});
}

void Workspace::choose_folder() {
	ask_path(Ask::Folder, "Open workspace folder", [this](fs::path p) { open_folder(p); });
}

void Workspace::ask_path(Ask kind, const std::string& prompt, std::function<void(fs::path)> done) {
	const fs::path start = roots_.empty() ? files::home() : current_root();
#ifdef __APPLE__
	// Raven has no native file dialogs on macOS and its own browser only takes the
	// folder it shows when nothing is selected: the system panels, through
	// osascript on a worker (the UI stays live)
	auto quote = [](std::string text) {
		for (size_t i = 0; (i = text.find_first_of("\\\"", i)) != std::string::npos; i += 2) text.insert(i, "\\");
		return "\"" + text + "\"";
	};
	const std::string where = " default location (POSIX file " + quote(files::generic(start)) + ")";
	std::string script;
	switch (kind) {
	case Ask::Folder: script = "POSIX path of (choose folder with prompt " + quote(prompt) + where + ")"; break;
	case Ask::OpenFile: script = "POSIX path of (choose file with prompt " + quote(prompt) + where + ")"; break;
	case Ask::SaveFile:
		script = "POSIX path of (choose file name with prompt " + quote(prompt) + " default name " +
			quote(display_name().substr(0, display_name().find(' ')) + WorkspaceFile::kExtension) + where + ")";
		break;
	}
	run_async([script, done = std::move(done)] {
		const ProcessResult result = Process::run({ "osascript", "-e", script }, files::home());
		std::string path = result.out;
		while (!path.empty() && (path.back() == '\n' || path.back() == '\r')) path.pop_back();
		if (!result.started || result.exit_code != 0 || path.empty()) return; // cancelled
		post_ui([done, path] { done(fs::path(path)); });
	});
#else
	RFileDialogDesc desc{};
	const std::string folder = files::generic(start);
	desc.parent = app_.window();
	desc.title = prompt.c_str();
	desc.directory = folder.empty() ? nullptr : folder.c_str();
	static const RFileFilter filter{ "Workspace", "*.ced-workspace" };
	const char* chosen = nullptr;
	switch (kind) {
	case Ask::Folder: chosen = Rfile_dialog_select_folder(&desc); break;
	case Ask::OpenFile:
		desc.filters = &filter;
		desc.filter_count = 1;
		chosen = Rfile_dialog_open(&desc);
		break;
	case Ask::SaveFile: {
		const std::string name = display_name().substr(0, display_name().find(' ')) + WorkspaceFile::kExtension;
		desc.file_name = name.c_str();
		desc.filters = &filter;
		desc.filter_count = 1;
		chosen = Rfile_dialog_save(&desc);
		break;
	}
	}
	if (chosen) done(fs::path(chosen));
#endif
}

} // namespace ed
