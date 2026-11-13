#include "workspace/explorer.hpp"

#include "app/editor_app.hpp"
#include "app/layout.hpp"
#include "claude/claude_sessions.hpp"
#include "core/files.hpp"
#include "core/ui_kit.hpp"
#include "editor/document_manager.hpp"
#include "features/global_search.hpp"
#include "git/git.hpp"
#include "lsp/lsp_manager.hpp"
#include "workspace/workspace.hpp"

#include <algorithm>
#include <cctype>
#include <format>

namespace ed {

namespace {

std::string parent_of(const std::string& path) {
	const size_t slash = path.rfind('/');
	return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

std::string leaf_of(const std::string& path) {
	const size_t slash = path.rfind('/');
	return slash == std::string::npos ? path : path.substr(slash + 1);
}

bool contains_ci(std::string_view haystack, std::string_view needle) {
	if (needle.empty()) return true;
	const auto it = std::search(haystack.begin(), haystack.end(), needle.begin(), needle.end(),
		[](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); });
	return it != haystack.end();
}

// colors of the badges (DESIGN.md: amber modified, emerald added, cyan untracked)
void badge_color(char status, float& r, float& g, float& b) {
	switch (status) {
	case 'M': r = 0.98f; g = 0.75f; b = 0.14f; break;
	case 'A': r = 0.20f; g = 0.83f; b = 0.60f; break;
	case 'U': r = 0.22f; g = 0.74f; b = 0.97f; break;
	case 'D': r = 1.00f; g = 0.71f; b = 0.67f; break;
	case 'C': r = 0.97f; g = 0.44f; b = 0.44f; break;
	default: r = g = b = 0.0f;
	}
}

} // namespace

// ---------------------------------------------------------------------------
//  Building
// ---------------------------------------------------------------------------

void Explorer::build_children_index() {
	children_.clear();
	const auto& entries = app_.workspace().entries();
	for (int i = 0; i < static_cast<int>(entries.size()); ++i) children_[parent_of(entries[static_cast<size_t>(i)].path)].push_back(i);
}

Explorer::Node* Explorer::add_node(Rid parent_item, const std::string& path, bool is_dir) {
	std::string deepest = path;
	std::string label = leaf_of(path);
	// a root of a multi-folder workspace: its own row, never merged with its child
	const bool root = app_.workspace().roots().multi() && path.find('/') == std::string::npos;
	// a folder whose only child is a folder: one row, "a/b/c"
	if (is_dir && !root && !Workspace::skipped_dir(label)) {
		const auto& entries = app_.workspace().entries();
		for (;;) {
			const auto it = children_.find(deepest);
			if (it == children_.end() || it->second.size() != 1) break;
			const IndexEntry& only = entries[static_cast<size_t>(it->second.front())];
			if (!only.is_dir || Workspace::skipped_dir(leaf_of(only.path))) break;
			deepest = only.path;
			label += "/" + leaf_of(only.path);
		}
	}
	// a root a Claude session linked: a chip after its name, in violet
	const WorkspaceRoot* linked = nullptr;
	if (root) {
		for (const WorkspaceRoot& r : app_.workspace().roots().list()) {
			if (r.linked && r.name == path) linked = &r;
		}
	}
	if (linked) label += linked->worktree ? "   [worktree · claude]" : "   [linked · claude]";
	nodes_.push_back({ deepest, label, is_dir });
	Node* node = &nodes_.back();
	node->linked = linked != nullptr;
	node->item = Rtree_view_add_item(tree_, parent_item, label.c_str());
	Rtree_item_set_user_handle(node->item, node);
	const Rid icon = is_dir ? app_.icons().get("folder") : app_.icons().for_file(label);
	if (icon != R_INVALID_ID) Rtree_item_set_icon(node->item, icon, 0, 0, 1, 1);
	by_path_[deepest] = node;
	if (is_dir) {
		const auto it = children_.find(deepest);
		if (it != children_.end() && !it->second.empty()) {
			// a placeholder child gives the folder its chevron until it is populated
			node->placeholder = Rtree_view_add_item(tree_, node->item, "…");
			pending_.push_back(node);
		} else {
			node->populated = true;
		}
	}
	apply_badge(*node);
	return node;
}

void Explorer::add_children(Node*, Rid parent_item, const std::string& folder) {
	const auto it = children_.find(folder);
	if (it == children_.end()) return;
	const auto& entries = app_.workspace().entries();
	for (int index : it->second) {
		const IndexEntry& e = entries[static_cast<size_t>(index)];
		add_node(parent_item, e.path, e.is_dir);
	}
}

void Explorer::populate(Node* node) {
	if (node->populated) return;
	node->populated = true;
	if (node->placeholder != R_INVALID_ID) Rtree_item_destroy(node->placeholder);
	node->placeholder = R_INVALID_ID;
	add_children(node, node->item, node->path);
}

// After input on the tree: folders the user expanded get their children.
void Explorer::check_expanded() {
	std::vector<Node*> expanded;
	for (Node* node : pending_) {
		if (!node->populated && Rtree_item_is_valid(node->item) && Rtree_item_is_expanded(node->item)) expanded.push_back(node);
	}
	if (expanded.empty()) return;
	std::erase_if(pending_, [&](Node* n) { return n->populated || std::find(expanded.begin(), expanded.end(), n) != expanded.end(); });
	for (Node* node : expanded) populate(node);
}

void Explorer::rebuild() {
	Workspace& ws = app_.workspace();
	set_text(root_label_, ws.display_name());
	set_text(branch_label_, app_.git().branch());
	// remember what was open
	std::vector<std::string> open_folders;
	for (const Node& n : nodes_) {
		if (n.is_dir && n.populated && Rtree_item_is_valid(n.item) && Rtree_item_is_expanded(n.item)) open_folders.push_back(n.path);
	}
	Rtree_view_clear_items(tree_);
	nodes_.clear();
	by_path_.clear();
	pending_.clear();
	build_children_index();
	if (!filter_text_.empty()) {
		apply_filter();
		return;
	}
	add_children(nullptr, R_INVALID_ID, "");
	// several roots: each one starts open
	if (ws.roots().multi()) {
		for (const WorkspaceRoot& r : ws.roots().list()) {
			if (std::find(open_folders.begin(), open_folders.end(), r.name) == open_folders.end()) open_folders.insert(open_folders.begin(), r.name);
		}
	}
	for (const auto& path : open_folders) {
		// folders were opened top-down, so parents come first
		if (auto it = by_path_.find(path); it != by_path_.end()) {
			populate(it->second);
			Rtree_item_set_expanded(it->second->item, R_TRUE);
		}
	}
}

// The filter shows matching files (name or path) under their folders, expanded.
void Explorer::apply_filter() {
	constexpr size_t kMaxMatches = 2000;
	Rtree_view_clear_items(tree_);
	nodes_.clear();
	by_path_.clear();
	pending_.clear();
	size_t matches = 0;
	for (const IndexEntry* e : app_.workspace().files()) {
		if (!contains_ci(e->path, filter_text_)) continue;
		// make sure every folder above exists
		Rid parent = R_INVALID_ID;
		std::string so_far;
		size_t start = 0;
		for (size_t slash; (slash = e->path.find('/', start)) != std::string::npos; start = slash + 1) {
			so_far = e->path.substr(0, slash);
			auto it = by_path_.find(so_far);
			if (it == by_path_.end()) {
				nodes_.push_back({ so_far, leaf_of(so_far), true, true });
				Node* folder = &nodes_.back();
				folder->item = Rtree_view_add_item(tree_, parent, folder->label.c_str());
				Rtree_item_set_user_handle(folder->item, folder);
				if (Rid icon = app_.icons().get("folder"); icon != R_INVALID_ID) Rtree_item_set_icon(folder->item, icon, 0, 0, 1, 1);
				Rtree_item_set_expanded(folder->item, R_TRUE);
				by_path_[so_far] = folder;
				it = by_path_.find(so_far);
			}
			parent = it->second->item;
		}
		nodes_.push_back({ e->path, leaf_of(e->path), false, true });
		Node* file = &nodes_.back();
		file->item = Rtree_view_add_item(tree_, parent, file->label.c_str());
		Rtree_item_set_user_handle(file->item, file);
		if (Rid icon = app_.icons().for_file(file->label); icon != R_INVALID_ID) Rtree_item_set_icon(file->item, icon, 0, 0, 1, 1);
		by_path_[e->path] = file;
		apply_badge(*file);
		if (++matches >= kMaxMatches) break;
	}
}

void Explorer::reveal(std::string_view relative_path) {
	if (!filter_text_.empty()) return;
	std::string path(relative_path);
	// populate every folder above, top-down
	size_t start = 0;
	for (size_t slash; (slash = path.find('/', start)) != std::string::npos; start = slash + 1) {
		const auto it = by_path_.find(path.substr(0, slash));
		if (it == by_path_.end()) continue; // inside a compacted chain
		populate(it->second);
		Rtree_item_set_expanded(it->second->item, R_TRUE);
	}
	if (const auto it = by_path_.find(path); it != by_path_.end()) {
		Rtree_view_set_selected_item(tree_, it->second->item);
		Rtree_view_scroll_to_item(tree_, it->second->item);
	}
}

// ---------------------------------------------------------------------------
//  Git badges
// ---------------------------------------------------------------------------

void Explorer::apply_badge(Node& node) {
	char status = 0;
	if (const auto it = git_.find(node.path); it != git_.end()) status = it->second;
	else if (node.is_dir) {
		// a folder takes the color of a changed file inside it
		const std::string prefix = node.path + "/";
		for (const auto& [path, s] : git_) {
			if (path.compare(0, prefix.size(), prefix) == 0) {
				status = 'M';
				break;
			}
		}
	}
	float r, g, b;
	badge_color(status, r, g, b);
	if (node.linked) Rtree_item_set_text_color(node.item, 0.74f, 0.76f, 1.0f, 1.0f); // a root linked by Claude
	else Rtree_item_set_text_color(node.item, r, g, b, status ? 1.0f : 0.0f);
	const std::string text = status && !node.is_dir ? std::format("{}   {}", node.label, status) : node.label;
	Rtree_item_set_text(node.item, text.c_str());
}

void Explorer::set_git_statuses(std::unordered_map<std::string, char> statuses) {
	git_ = std::move(statuses);
	for (Node& node : nodes_) {
		if (Rtree_item_is_valid(node.item)) apply_badge(node);
	}
	set_text(branch_label_, app_.git().branch());
}

// ---------------------------------------------------------------------------
//  File operations
// ---------------------------------------------------------------------------

Explorer::Node* Explorer::selected() const {
	const Rid item = Rtree_view_get_selected_item(tree_);
	return item == R_INVALID_ID ? nullptr : static_cast<Node*>(Rtree_item_get_user_handle(item));
}

std::string Explorer::target_folder() const {
	const Node* node = selected();
	if (!node) return "";
	return node->is_dir ? node->path : parent_of(node->path);
}

void Explorer::new_entry(bool folder) {
	Workspace& ws = app_.workspace();
	if (!ws.has_folder()) return;
	const std::string where = target_folder();
	const auto name = prompt_text(app_.window(), folder ? "New folder" : "New file",
		where.empty() ? "In the workspace root" : "In " + where, "");
	if (!name || name->empty()) return;
	const std::string relative = where.empty() ? *name : where + "/" + *name;
	const fs::path path = ws.absolute(relative);
	std::error_code error;
	if (fs::exists(path, error)) {
		app_.status("{} already exists.", relative);
		return;
	}
	if (folder) fs::create_directories(path, error);
	else {
		fs::create_directories(path.parent_path(), error);
		files::write(path, "");
	}
	ws.reindex();
	if (!folder) app_.docs().open(path);
}

// a root of a multi-folder workspace (renaming or deleting it would touch the project itself)
bool Explorer::is_root(const Node& node) const {
	return app_.workspace().roots().multi() && node.path.find('/') == std::string::npos;
}

void Explorer::rename_selected() {
	Node* node = selected();
	if (!node) return;
	if (is_root(*node)) {
		app_.status("{} is a folder of the workspace: \"Remove Folder from Workspace\" takes it out.", node->path);
		return;
	}
	const auto name = prompt_text(app_.window(), "Rename", node->path, leaf_of(node->path));
	if (!name || name->empty() || *name == leaf_of(node->path)) return;
	const std::string parent = parent_of(node->path);
	const fs::path from = app_.workspace().absolute(node->path);
	const fs::path to = app_.workspace().absolute(parent.empty() ? *name : parent + "/" + *name);
	std::error_code exists_error;
	if (fs::exists(to, exists_error)) {
		app_.status("Cannot rename: {} already exists", files::generic(to));
		return;
	}
	const std::string old_stem = from.stem().string();
	// the language servers update the references first (imports, `mod` lines), then the file moves
	app_.lsp().will_rename(from, to, [this, from, to, old_stem](bool handled) {
		std::error_code error;
		fs::rename(from, to, error);
		if (error) {
			app_.status("Cannot rename: {}", error.message());
			return;
		}
		app_.docs().path_renamed(from, &to);
		app_.lsp().did_rename(from, to);
		app_.workspace().reindex();
		app_.git().refresh();
		if (handled) {
			app_.status("Renamed to {}; references updated by the language server", files::generic(to.filename()));
			return;
		}
		// no server for it: show where the old name is used, to update by hand
		app_.global_search().search_for(old_stem, true);
		app_.status("Renamed to {}; no language server updated references: search results for \"{}\"", files::generic(to.filename()), old_stem);
	});
}

void Explorer::delete_selected() {
	Node* node = selected();
	if (!node) return;
	if (is_root(*node)) {
		app_.status("{} is a folder of the workspace: \"Remove Folder from Workspace\" takes it out.", node->path);
		return;
	}
	if (!confirm(app_.window(), "Delete", "Delete " + node->path + (node->is_dir ? " and everything in it?" : "?"))) return;
	const fs::path path = app_.workspace().absolute(node->path);
	std::error_code error;
	fs::remove_all(path, error);
	if (error) {
		app_.status("Cannot delete: {}", error.message());
		return;
	}
	app_.docs().path_renamed(path, nullptr);
	app_.workspace().reindex();
}

void Explorer::collapse_all() {
	for (Node& node : nodes_) {
		if (node.is_dir && Rtree_item_is_valid(node.item)) Rtree_item_set_expanded(node.item, R_FALSE);
	}
}

void Explorer::open_context_menu(float x, float y) {
	if (menu_ == R_INVALID_ID) {
		menu_ = Rwidget_create(R_WIDGET_MENU);
		auto add = [this](const char* text, const char* action) { Rwidget_set_action(Rmenu_add_item(menu_, text), action); };
		add("New File...", "explorer.new_file");
		add("New Folder...", "explorer.new_folder");
		Rmenu_add_separator(menu_);
		add("Rename...", "explorer.rename");
		add("Delete", "explorer.delete");
		Rmenu_add_separator(menu_);
		add("Copy Path", "explorer.copy_path");
		add("Copy Relative Path", "explorer.copy_relative");
		add("Search in Folder", "explorer.search_here");
		Rmenu_add_separator(menu_);
		add("Add Folder to Workspace...", "workspace.add_folder");
		add("Remove Folder from Workspace...", "workspace.remove_folder");
		add("Keep in Workspace (linked folder)", "explorer.keep_root");
		add("Unlink (linked folder)", "explorer.unlink_root");
		Rmenu_add_separator(menu_);
		add("Send to Claude", "explorer.send_to_claude");
		add("New Claude Session Here", "explorer.claude_here");
	}
	Rmenu_open(menu_, app_.window(), x, y);
}

// ---------------------------------------------------------------------------
//  Events
// ---------------------------------------------------------------------------

void Explorer::on_activated(Rid, Rid item, void* user_data) {
	auto* self = static_cast<Explorer*>(user_data);
	auto* node = static_cast<Node*>(Rtree_item_get_user_handle(item));
	if (!node) return;
	if (node->is_dir) {
		self->populate(node);
		Rtree_item_set_expanded(item, !Rtree_item_is_expanded(item));
	} else {
		self->app_.docs().open(self->app_.workspace().absolute(node->path));
	}
}

void Explorer::on_context(Rid, Rid, float x, float y, void* user_data) {
	static_cast<Explorer*>(user_data)->open_context_menu(x, y);
}

int Explorer::on_tree_event(Rid, const REvent* event, void* user_data) {
	auto* self = static_cast<Explorer*>(user_data);
	if (event->type == R_EVENT_MOUSE_UP || event->type == R_EVENT_KEY_DOWN) {
		// the tree handles the event first; look at what it expanded afterwards
		post_ui([self] { self->check_expanded(); });
	}
	return R_FALSE;
}

void Explorer::on_filter_changed(Rid, const char* text, void* user_data) {
	auto* self = static_cast<Explorer*>(user_data);
	self->filter_text_ = text ? text : "";
	// a pause in typing rebuilds the tree once
	self->filter_timer_.start(0.12, false, [self] { self->rebuild(); });
}

void Explorer::init() {
	tree_ = app_.widget("explorer");
	filter_ = app_.widget("explorer.filter");
	root_label_ = app_.widget("explorer.root");
	branch_label_ = app_.widget("explorer.branch");
	Rtree_view_set_activated_callback(tree_, &Explorer::on_activated, this);
	Rtree_view_set_context_callback(tree_, &Explorer::on_context, this);
	Rwidget_set_event_callback(tree_, &Explorer::on_tree_event, this);
	Rtext_input_set_changed_callback(filter_, &Explorer::on_filter_changed, this);
	app_.workspace().on_indexed([this] { rebuild(); });

	auto& c = app_.commands();
	c.add("explorer.new_file", "New File in Explorer...", "", [this] { new_entry(false); });
	c.add("explorer.new_folder", "New Directory...", "", [this] { new_entry(true); });
	c.add("explorer.rename", "Rename File...", "", [this] { rename_selected(); });
	c.add("explorer.delete", "Delete File...", "", [this] { delete_selected(); });
	c.add("explorer.refresh", "Refresh Explorer", "", [this] { app_.workspace().reindex(); });
	c.add("explorer.collapse", "Collapse Folders", "", [this] { collapse_all(); });
	c.add("explorer.copy_path", "Copy Path of Selection", "", [this] {
		if (Node* n = selected()) Rclipboard_set_text(files::generic(app_.workspace().absolute(n->path)).c_str());
	});
	c.add("explorer.claude_here", "New Claude Session in Selected Folder", "", [this] {
		if (Node* n = selected()) {
			const fs::path path = app_.workspace().absolute(n->path);
			std::error_code error;
			app_.claude().new_session(fs::is_directory(path, error) ? path : path.parent_path());
		}
	});
	c.add("explorer.send_to_claude", "Send Selection to Claude", "", [this] {
		if (Node* n = selected()) app_.claude().send_paths({ app_.workspace().absolute(n->path) });
	});
	// a root linked by a Claude session: kept as a folder of the workspace, or taken out
	auto linked_index = [this]() -> int {
		const Node* n = selected();
		if (!n || !is_root(*n)) return -1;
		const auto& list = app_.workspace().roots().list();
		for (size_t i = 0; i < list.size(); ++i) {
			if (list[i].name == n->path && list[i].linked) return static_cast<int>(i);
		}
		return -1;
	};
	c.add("explorer.keep_root", "Keep Linked Folder in Workspace", "", [this, linked_index] {
		const int i = linked_index();
		if (i < 0) app_.status("Select a linked folder (a root marked \"linked\" or \"worktree\").");
		else app_.workspace().keep_root(static_cast<size_t>(i));
	});
	c.add("explorer.unlink_root", "Unlink Folder from Workspace", "", [this, linked_index] {
		const int i = linked_index();
		if (i < 0) app_.status("Select a linked folder (a root marked \"linked\" or \"worktree\").");
		else app_.workspace().unlink_root(static_cast<size_t>(i));
	});
	c.add("explorer.copy_relative", "Copy Relative Path", "", [this] {
		if (Node* n = selected()) Rclipboard_set_text(n->path.c_str());
	});
	c.add("explorer.reveal", "Reveal Current File in Explorer", "", [this] {
		if (Document* doc = app_.docs().current(); doc && !doc->untitled()) {
			app_.layout().reveal_sidebar(SidebarPage::Explorer);
			reveal(app_.workspace().relative(doc->path()));
		}
	});
	c.add("explorer.search_here", "Search in Folder", "", [this] { app_.commands().run("sidebar.search"); });
}

} // namespace ed
