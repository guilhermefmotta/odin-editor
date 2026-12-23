#include "workspace/file_tree_view.hpp"
#include "workspace/file_kind.hpp"

#include "app/editor_app.hpp"

#include <algorithm>
#include <format>

namespace ed {

namespace {

// Obsidian Glass: amber modified, emerald added, sky untracked, red deleted / conflict, violet renamed
constexpr uint32_t kAmber = 0xFBBF24, kGreen = 0x34D399, kSky = 0x38BDF8, kRed = 0xF87171, kViolet = 0xA78BFA,
				   kIcon = 0x8B93A7;

uint32_t badge_rgb(char status) {
	switch (status) {
	case 'M': return kAmber;
	case 'A': return kGreen;
	case 'U': return kSky;
	case 'D': return kRed;
	case 'R': return kViolet;
	case 'C': return kRed;
	default: return 0;
	}
}

void rgb(uint32_t c, float& r, float& g, float& b) {
	r = static_cast<float>((c >> 16) & 0xFF) / 255.0f;
	g = static_cast<float>((c >> 8) & 0xFF) / 255.0f;
	b = static_cast<float>(c & 0xFF) / 255.0f;
}

} // namespace

namespace {
std::vector<FileTreeView*>& trees() {
	static std::vector<FileTreeView*> all;
	return all;
}
} // namespace

FileTreeView::~FileTreeView() { std::erase(trees(), this); }

void FileTreeView::restyle_all() {
	for (FileTreeView* t : trees()) t->refresh_badges();
}

FileTreeView::FileTreeView(EditorApp& app, Rid tree, TreeSource& source) : app_(app), tree_(tree), source_(source) {
	trees().push_back(this);
	if (tree_ == R_INVALID_ID) return;
	Rtree_view_set_activated_callback(tree_, &FileTreeView::on_activated, this);
	Rtree_view_set_selection_changed_callback(tree_, &FileTreeView::on_selected, this);
	Rtree_view_set_context_callback(tree_, &FileTreeView::on_context_cb, this);
	Rtree_view_set_check_callback(tree_, &FileTreeView::on_check_cb, this);
	Rwidget_set_event_callback(tree_, &FileTreeView::on_event, this);
	Rtree_view_set_style(tree_, R_TREE_STYLE_GUIDES | R_TREE_STYLE_GLOW);
}

FileTreeView::Node* FileTreeView::add(Rid parent_item, TreeRow row) {
	std::vector<TreeRow> given = std::move(row.children);
	row.children.clear();
	nodes_.push_back({ std::move(row) });
	Node* node = &nodes_.back();
	node->item = Rtree_view_add_item(tree_, parent_item, node->row.label.c_str());
	Rtree_item_set_user_handle(node->item, node);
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
	refresh_folder_icons();
}

void FileTreeView::apply_look(Node& node) {
	const bool open = node.row.is_dir && Rtree_item_is_expanded(node.item);
	const bool active_file = !active_.empty() && !node.row.is_dir && node.row.key == active_.back();
	const bool on_path = node.row.is_dir && std::find(active_.begin(), active_.end(), node.row.key) != active_.end();
	// macOS (Finder) look: filled folders, amber when closed, the accent when open or on the open
	// file's path (the root too); files show their kind as a small colored word ("go", "xml", "h")
	FileLook look = node.row.icon.empty() ? file_look(node.row.label, node.row.is_dir, open) : FileLook{ node.row.icon.c_str(), 0 };
	float ar = 0, ag = 0, ab = 0, aa = 1, ir = 0, ig = 0, ib = 0, ia = 1;
	Rtheme_get_color(R_COLOR_ACCENT, &ar, &ag, &ab, &aa);
	Rtheme_get_color(R_COLOR_TEXT_PLACEHOLDER, &ir, &ig, &ib, &ia);
	const bool dark = Rtheme_is_dark() != 0;
	const bool folder = node.row.is_dir && std::string_view(look.icon).starts_with("folder");
	float r, g, b;
	if (folder) look.icon = open ? "folder_open_fill" : "folder_fill";
	const FileKind kind = node.row.is_dir || !node.row.icon.empty() ? FileKind{} : file_kind(node.row.label);
	if (kind.word) {
		rgb(dark ? kind.dark : kind.light, r, g, b);
		Rtree_item_set_icon_text(node.item, kind.word, r, g, b, 1.0f);
	} else {
		Rtree_item_set_icon_text(node.item, nullptr, 0, 0, 0, 0);
	}
	if (const Rid icon = app_.icons().get(look.icon); icon != R_INVALID_ID) {
		Rtree_item_set_icon(node.item, icon, 0, 0, 1, 1);
		if (folder && (open || on_path)) Rtree_item_set_icon_tint(node.item, ar, ag, ab, 1.0f);
		else if (folder) {
			rgb(dark ? 0xF2B33D : 0xF0A020, r, g, b); // Finder's folders, warm
			Rtree_item_set_icon_tint(node.item, r, g, b, 1.0f);
		} else if (active_file) Rtree_item_set_icon_tint(node.item, ar, ag, ab, 1.0f);
		else if (look.tint && look.tint != kIcon) {
			rgb(look.tint, r, g, b);
			Rtree_item_set_icon_tint(node.item, r, g, b, 1.0f);
		} else Rtree_item_set_icon_tint(node.item, ir, ig, ib, 1.0f);
	}
	// the text: the accent on the open file and its folder, git's color on changed files, the source's, else the theme's
	const bool parent_of_active = on_path && active_.size() >= 2 && node.row.key == active_[active_.size() - 2];
	const char git = node.row.is_dir ? 0 : source_.badge(node.row);
	if (parent_of_active || active_file) {
		Rtree_item_set_text_color(node.item, ar, ag, ab, 1.0f);
	} else if (node.row.color) {
		rgb(node.row.color, r, g, b);
		Rtree_item_set_text_color(node.item, r, g, b, 1.0f);
	} else if (git == 'M' || git == 'A' || git == 'U' || git == 'D' || git == 'C') {
		const uint32_t c = git == 'M' ? (dark ? 0xFBBF24 : 0xB45309) : git == 'D' || git == 'C' ? (dark ? 0xF87171 : 0xC81E1E)
																		  : (dark ? 0x4ADE80 : 0x15803D);
		rgb(c, r, g, b);
		Rtree_item_set_text_color(node.item, r, g, b, 1.0f);
	} else if (node.row.dim) {
		float tr = 0, tg = 0, tb = 0, ta = 1;
		Rtheme_get_color(R_COLOR_TEXT, &tr, &tg, &tb, &ta);
		Rtree_item_set_text_color(node.item, tr, tg, tb, 0.42f); // out of the search scope: faded
	} else {
		Rtree_item_set_text_color(node.item, 0, 0, 0, 0.0f); // the theme's
	}
	if (node.row.dim && folder) Rtree_item_set_icon_tint(node.item, ir, ig, ib, 0.55f);
	Rtree_item_set_check(node.item, node.row.check);
	Rtree_item_set_text(node.item, node.row.label.c_str());
	// git: a pill with the letter on files (folders: none)
	const char status = git;
	if (const uint32_t c = badge_rgb(status)) {
		const char letter[2] = { status, 0 };
		rgb(c, r, g, b);
		Rtree_item_set_badge(node.item, letter, r, g, b, 1.0f);
	} else if (!node.row.pill.empty()) {
		rgb(dark ? 0x98989D : 0x8E8E93, r, g, b); // macOS secondary gray
		Rtree_item_set_badge(node.item, node.row.pill.c_str(), r, g, b, 1.0f);
	} else {
		Rtree_item_set_badge(node.item, nullptr, 0, 0, 0, 0);
	}
	const std::string hint = source_.hint(node.row);
	Rtree_item_set_hint(node.item, hint.empty() ? nullptr : hint.c_str());
}

void FileTreeView::refresh_folder_icons() {
	for (Node& node : nodes_) {
		if (!node.row.is_dir || !node.row.icon.empty() || !Rtree_item_is_valid(node.item)) continue;
		const bool open = Rtree_item_is_expanded(node.item) != 0;
		if (open == node.shown_open) continue;
		node.shown_open = open;
		apply_look(node); // open: the blue open folder; closed: the amber one
	}
}

void FileTreeView::set_active(std::vector<std::string> keys) {
	if (keys == active_) return;
	std::vector<std::string> before = std::move(active_);
	active_ = std::move(keys);
	// only the rows whose look changes
	for (const std::vector<std::string>* list : { &before, &active_ }) {
		for (const std::string& key : *list) {
			if (const auto it = by_key_.find(key); it != by_key_.end() && Rtree_item_is_valid(it->second->item)) apply_look(*it->second);
		}
	}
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
	refresh_folder_icons();
}

std::vector<Rid> FileTreeView::shown_items() const {
	std::vector<Rid> out;
	if (tree_ == R_INVALID_ID) return out;
	std::vector<Rid> stack;
	for (int i = Rtree_view_get_item_count(tree_); i-- > 0;) stack.push_back(Rtree_view_get_item(tree_, i));
	while (!stack.empty()) {
		const Rid item = stack.back();
		stack.pop_back();
		if (!Rtree_item_is_valid(item) || !Rtree_item_get_user_handle(item)) continue; // a placeholder
		out.push_back(item);
		if (!Rtree_item_is_expanded(item)) continue;
		for (int i = Rtree_item_get_child_count(item); i-- > 0;) stack.push_back(Rtree_item_get_child(item, i));
	}
	return out;
}

bool FileTreeView::step(int delta) {
	const std::vector<Rid> items = shown_items();
	if (items.empty()) return false;
	const Rid current = Rtree_view_get_selected_item(tree_);
	const auto it = std::find(items.begin(), items.end(), current);
	int at = 0;
	if (it != items.end())
		at = std::clamp(static_cast<int>(it - items.begin()) + delta, 0, static_cast<int>(items.size()) - 1);
	const Rid next = items[static_cast<size_t>(at)];
	Rtree_view_clear_selection(tree_);
	Rtree_view_set_selected_item(tree_, next);
	Rtree_view_scroll_to_item(tree_, next);
	return true;
}

const TreeRow* FileTreeView::first_file() const {
	for (const Rid item : shown_items()) {
		const auto* node = static_cast<const Node*>(Rtree_item_get_user_handle(item));
		if (node && !node->row.is_dir) return &node->row;
	}
	return nullptr;
}

void FileTreeView::each_row(const std::function<void(const TreeRow&, int depth)>& visit) const {
	for (const Rid item : shown_items()) {
		const auto* node = static_cast<const Node*>(Rtree_item_get_user_handle(item));
		if (!node) continue;
		int depth = 0;
		for (Rid up = Rtree_item_get_parent(item); up != R_INVALID_ID; up = Rtree_item_get_parent(up)) ++depth;
		visit(node->row, depth);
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

void FileTreeView::select_keys(const std::vector<std::string>& keys) {
	if (tree_ == R_INVALID_ID) return;
	Rtree_view_clear_selection(tree_);
	bool first = true;
	for (const std::string& key : keys) {
		const auto it = by_key_.find(key);
		if (it == by_key_.end()) continue;
		if (first) Rtree_view_set_selected_item(tree_, it->second->item);
		Rtree_item_set_selected(it->second->item, R_TRUE);
		first = false;
	}
}

void FileTreeView::set_multi_select(bool on) {
	if (tree_ != R_INVALID_ID) Rtree_view_set_multi_select(tree_, on ? R_TRUE : R_FALSE);
}

std::vector<const TreeRow*> FileTreeView::selection() const {
	std::vector<const TreeRow*> out;
	if (tree_ == R_INVALID_ID) return out;
	const int count = Rtree_view_get_selection_count(tree_);
	for (int i = 0; i < count; ++i) {
		const Rid item = Rtree_view_get_selection(tree_, i);
		if (const auto* node = item == R_INVALID_ID ? nullptr : static_cast<const Node*>(Rtree_item_get_user_handle(item))) out.push_back(&node->row);
	}
	if (out.empty()) {
		if (const TreeRow* one = selected()) out.push_back(one);
	}
	return out;
}

void FileTreeView::update_rows(const std::function<void(TreeRow&)>& fix) {
	for (Node& node : nodes_) {
		if (!Rtree_item_is_valid(node.item)) continue;
		const int check = node.row.check;
		const bool dim = node.row.dim;
		const std::string pill = node.row.pill;
		fix(node.row);
		if (node.row.check != check || node.row.dim != dim || node.row.pill != pill) apply_look(node);
	}
}

void FileTreeView::on_check_cb(Rid, Rid item, void* user_data) {
	auto* self = static_cast<FileTreeView*>(user_data);
	const auto* node = item == R_INVALID_ID ? nullptr : static_cast<const Node*>(Rtree_item_get_user_handle(item));
	if (!node || !self->on_check) return;
	const TreeRow row = node->row; // the callback may rebuild the tree
	post_ui([self, row] {
		if (self->on_check) self->on_check(row);
	});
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
	if (event->type == R_EVENT_KEY_DOWN && self->on_key && self->on_key(*event)) return R_TRUE;
	if (event->type == R_EVENT_MOUSE_UP || event->type == R_EVENT_KEY_DOWN) {
		// the tree handles the event first; look at what it expanded afterwards
		post_ui([self] {
			self->check_expanded();
			self->refresh_folder_icons();
		});
	}
	return R_FALSE;
}

} // namespace ed
