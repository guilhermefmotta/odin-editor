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
#include <fstream>
#include <memory>

namespace ed {

namespace {

constexpr std::string_view kSkipped[] = {
	".git", ".hg", ".svn", "node_modules", ".zig-cache", "zig-out", "target", "build", "dist",
	".cache", ".idea", ".vscode", "__pycache__", ".venv", "venv", ".gradle", "DerivedData",
};

void scan(const fs::path& root, const std::string& relative, int depth, std::vector<IndexEntry>& out) {
	if (depth > 32 || out.size() >= Workspace::kMaxEntries) return;
	for (const auto& entry : files::list(relative.empty() ? root : root / fs::path(relative))) {
		const std::string name = entry.path().filename().string();
		if (name == ".DS_Store") continue;
		std::error_code error;
		const bool is_dir = entry.is_directory(error);
		std::string child = relative.empty() ? name : relative + "/" + name;
		out.push_back({ child, is_dir, depth });
		if (out.size() >= Workspace::kMaxEntries) return;
		if (is_dir && !Workspace::skipped_dir(name)) scan(root, child, depth + 1, out);
	}
}

} // namespace

bool Workspace::skipped_dir(std::string_view name) {
	return std::find(std::begin(kSkipped), std::end(kSkipped), name) != std::end(kSkipped);
}

std::string Workspace::relative(const fs::path& path) const { return files::relative_to(path, folder_); }

fs::path Workspace::absolute(std::string_view relative_path) const { return folder_ / fs::path(std::string(relative_path)); }

void Workspace::reindex() {
	if (folder_.empty()) return;
	const int generation = ++generation_;
	indexing_ = true;
	run_async([this, generation, root = folder_] {
		auto result = std::make_shared<std::vector<IndexEntry>>();
		scan(root, "", 0, *result);
		post_ui([this, generation, result] {
			if (generation != generation_) return; // a newer scan replaced it
			entries_ = std::move(*result);
			files_.clear();
			files_.reserve(entries_.size());
			for (const auto& e : entries_) {
				if (!e.is_dir) files_.push_back(&e);
			}
			indexing_ = false;
			for (auto& listener : listeners_) listener();
			app_.status("Indexed {} files.", files_.size());
		});
	});
}

void Workspace::open_folder(const fs::path& path) {
	std::error_code error;
	const fs::path absolute = fs::weakly_canonical(path, error);
	if (error || !fs::is_directory(absolute, error)) {
		app_.status("Not a folder: {}", files::generic(path));
		return;
	}
	// another workspace: its tabs replace this one's (kept for when it is opened again)
	const bool switching = !folder_.empty() && !files::same_path(folder_, absolute);
	if (switching) {
		app_.session().save_tabs(folder_);
		if (!app_.docs().close_all()) return; // unsaved work, and the user cancelled
	}
	folder_ = absolute;
	// the workspace's own editor.toml goes over the user's
	if (fs::exists(folder_ / "editor.toml", error)) {
		app_.config().load_file(folder_ / "editor.toml");
		app_.docs().apply_options();
		app_.keymap().set_mode(app_.config().keymap);
	}
	entries_.clear();
	files_.clear();
	app_.explorer().rebuild();
	reindex();
	app_.git().refresh();
	app_.session().restore_tabs(folder_);
	app_.refresh_chrome();
	app_.status("Opened {}", files::generic(folder_));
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
	c.add("workspace.recent", "Switch to Recent File", "Ctrl+Tab", [this] { switch_to_recent(); });
	c.add("workspace.reindex", "Reindex Workspace Files", "", [this] { reindex(); });
	c.add("file.open_folder", "Open Workspace Folder...", "Mod+Shift+K", [this] { choose_folder(); });
}

void Workspace::choose_folder() {
#ifdef __APPLE__
	// Raven has no native folder dialog on macOS and its own browser only takes
	// the folder it shows when nothing is selected: the system panel (Open
	// takes the folder you are in). osascript waits on a worker; the UI stays live.
	const fs::path start = folder_.empty() ? files::home() : folder_;
	std::string location = files::generic(start);
	for (size_t i = 0; (i = location.find_first_of("\\\"", i)) != std::string::npos; i += 2) location.insert(i, "\\");
	const std::string script = "POSIX path of (choose folder with prompt \"Open workspace folder\" default location (POSIX file \"" + location + "\"))";
	run_async([this, script] {
		const ProcessResult result = Process::run({ "osascript", "-e", script }, files::home());
		std::string path = result.out;
		while (!path.empty() && (path.back() == '\n' || path.back() == '\r')) path.pop_back();
		if (!result.started || result.exit_code != 0 || path.empty()) return; // cancelled
		post_ui([this, path] { open_folder(path); });
	});
#else
	{
		RFileDialogDesc desc{};
		const std::string folder = files::generic(folder_);
		desc.parent = app_.window();
		desc.title = "Open workspace folder";
		desc.directory = folder.empty() ? nullptr : folder.c_str();
		if (const char* chosen = Rfile_dialog_select_folder(&desc)) open_folder(chosen);
	}
#endif
}

} // namespace ed
