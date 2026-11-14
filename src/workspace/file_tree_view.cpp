#include "workspace/file_tree_view.hpp"

#include "app/editor_app.hpp"

#include <algorithm>
#include <format>

namespace ed {

namespace {

// colors of the badges (DESIGN.md: amber modified, emerald added, cyan untracked)
bool badge_color(char status, float& r, float& g, float& b) {
	switch (status) {
	case 'M': r = 0.98f; g = 0.75f; b = 0.14f; return true;
	case 'A': r = 0.20f; g = 0.83f; b = 0.60f; return true;
	case 'U': r = 0.22f; g = 0.74f; b = 0.97f; return true;
	case 'D': r = 1.00f; g = 0.71f; b = 0.67f; return true;
	case 'C': r = 0.97f; g = 0.44f; b = 0.44f; return true;
	default: r = g = b = 0.0f; return false;
	}
}

} // namespace

FileTreeView::FileTreeView(EditorApp& app, Rid tree, TreeSource& source) : app_(app), tree_(tree), source_(source) {
	if (tree_ == R_INVALID_ID) return;
	Rtree_view_set_activated_callback(tree_, &FileTreeView::on_activated, this);
	Rtree_view_set_selection_changed_callback(tree_, &FileTreeView::on_selected, this);
	Rtree_view_set_context_callback(tree_, &FileTreeView::on_context_cb, this);
	Rwidget_set_event_callback(tree_, &FileTreeView::on_event, this);
}

FileTreeView::Node* FileTreeView::add(Rid parent_item, TreeRow row) {
	std::vector<TreeRow> given = std::move(row.children);
	row.children.clear();
	nodes_.push_back({ std::move(row) });
	Node* node = &nodes_.back();
	node->item = Rtree_view_add_item(tree_, parent_item, node->row.label.c_str());
	Rtree_item_set_user_handle(node->item, node);
	const std::string& name = node->row.icon;
	const Rid icon = !name.empty() ? app_.icons().get(name)
		: node->row.is_dir ? app_.icons().get("folder") : app_.icons().for_file(node->row.label);
	if (icon != R_INVALID_ID) Rtree_item_set_icon(node->item, icon, 0, 0, 1, 1);
	by_key_[node->row.key] = node;
	if (!given.empty()) {
		// filter results: shown at once, open
		node->populated = true;
		for (TreeRow& child : given) add(node->item, std::move(child));
		Rtree_item_set_expanded(node->item, R_TRUE);
	} else if (node->row.is_dir && node->row.lazy) {
		// a placeholder child gives the folder its chevron until it is populated
		node->placeholder = Rtree_view_add_item(tree_, node->item, "…");
		pending_.push_back(node);
	} else {
		node->populated = true;
	}
	apply_look(*node);
	return node;
}

void FileTreeView::populate(Node* node) {
	if (node->populated) return;
	node->populated = true;
	if (node->placeholder != R_INVALID_ID) Rtree_item_destroy(node->placeholder);
	node->placeholder = R_INVALID_ID;
	for (TreeRow& child : source_.children(node->row)) add(node->item, std::move(child));
}

// After input on the tree: folders the user expanded get their children.
void FileTreeView::check_expanded() {
	std::vector<Node*> expanded;
	for (Node* node : pending_) {
		if (!node->populated && Rtree_item_is_valid(node->item) && Rtree_item_is_expanded(node->item)) expanded.push_back(node);
	}
	if (expanded.empty()) return;
	std::erase_if(pending_, [&](Node* n) { return n->populated || std::find(expanded.begin(), expanded.end(), n) != expanded.end(); });
	for (Node* node : expanded) populate(node);
}

void FileTreeView::rebuild() { rebuild({}); }

void FileTreeView::rebuild(const std::vector<std::string>& open_too) {
	if (tree_ == R_INVALID_ID) return;
	// what was open comes back open (parents were opened first, so they come first)
	std::vector<std::string> open;
	for (const Node& n : nodes_) {
		if (n.row.is_dir && n.populated && Rtree_item_is_valid(n.item) && Rtree_item_is_expanded(n.item)) open.push_back(n.row.key);
	}
	for (const std::string& k : open_too) {
		if (std::find(open.begin(), open.end(), k) == open.end()) open.insert(open.begin(), k);
	}
	Rtree_view_clear_items(tree_);
	nodes_.clear();
	by_key_.clear();
	pending_.clear();
	std::vector<TreeRow> roots = source_.roots();
	top_level_ = roots.size();
	for (TreeRow& row : roots) add(R_INVALID_ID, std::move(row));
	for (const std::string& key : open) {
		if (const auto it = by_key_.find(key); it != by_key_.end()) {
			populate(it->second);
			Rtree_item_set_expanded(it->second->item, R_TRUE);
		}
	}
}

void FileTreeView::apply_look(Node& node) {
	const char status = source_.badge(node.row);
	float r, g, b;
	if (badge_color(status, r, g, b)) Rtree_item_set_text_color(node.item, r, g, b, 1.0f);
	else if (node.row.color)
		Rtree_item_set_text_color(node.item, static_cast<float>((node.row.color >> 16) & 0xFF) / 255.0f,
			static_cast<float>((node.row.color >> 8) & 0xFF) / 255.0f, static_cast<float>(node.row.color & 0xFF) / 255.0f, 1.0f);
	else Rtree_item_set_text_color(node.item, 0, 0, 0, 0.0f); // the theme's
	const std::string text = status && !node.row.is_dir ? std::format("{}   {}", node.row.label, status) : node.row.label;
	Rtree_item_set_text(node.item, text.c_str());
}

void FileTreeView::refresh_badges() {
	for (Node& node : nodes_) {
		if (Rtree_item_is_valid(node.item)) apply_look(node);
	}
}

void FileTreeView::collapse_all() {
	for (Node& node : nodes_) {
		if (node.row.is_dir && Rtree_item_is_valid(node.item)) Rtree_item_set_expanded(node.item, R_FALSE);
	}
}

const TreeRow* FileTreeView::selected() const {
	if (tree_ == R_INVALID_ID) return nullptr;
	const Rid item = Rtree_view_get_selected_item(tree_);
	const auto* node = item == R_INVALID_ID ? nullptr : static_cast<const Node*>(Rtree_item_get_user_handle(item));
	return node ? &node->row : nullptr;
}

void FileTreeView::reveal(const std::vector<std::string>& keys) {
	Node* last = nullptr;
	for (const std::string& key : keys) {
		const auto it = by_key_.find(key);
		if (it == by_key_.end()) continue; // inside a compacted chain
		last = it->second;
		if (last->row.is_dir && &key != &keys.back()) {
			populate(last);
			Rtree_item_set_expanded(last->item, R_TRUE);
		}
	}
	if (last) {
		Rtree_view_set_selected_item(tree_, last->item);
		Rtree_view_scroll_to_item(tree_, last->item);
	}
}

void FileTreeView::on_activated(Rid, Rid item, void* user_data) {
	auto* self = static_cast<FileTreeView*>(user_data);
	auto* node = static_cast<Node*>(Rtree_item_get_user_handle(item));
	if (!node) return;
	if (node->row.is_dir) {
		self->populate(node);
		Rtree_item_set_expanded(item, !Rtree_item_is_expanded(item));
	} else if (self->on_open) {
		const TreeRow row = node->row; // the callback may rebuild the tree
		self->on_open(row);
	}
}

void FileTreeView::on_selected(Rid, Rid, void* user_data) {
	auto* self = static_cast<FileTreeView*>(user_data);
	if (self->on_select) self->on_select();
}

void FileTreeView::on_context_cb(Rid, Rid item, float x, float y, void* user_data) {
	auto* self = static_cast<FileTreeView*>(user_data);
	const auto* node = item == R_INVALID_ID ? nullptr : static_cast<const Node*>(Rtree_item_get_user_handle(item));
	if (self->on_context) self->on_context(node ? &node->row : nullptr, x, y);
}

int FileTreeView::on_event(Rid, const REvent* event, void* user_data) {
	auto* self = static_cast<FileTreeView*>(user_data);
	if (event->type == R_EVENT_MOUSE_UP || event->type == R_EVENT_KEY_DOWN) {
		// the tree handles the event first; look at what it expanded afterwards
		post_ui([self] { self->check_expanded(); });
	}
	return R_FALSE;
}

} // namespace ed
