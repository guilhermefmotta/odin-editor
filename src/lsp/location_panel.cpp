#include "lsp/location_panel.hpp"

#include "app/editor_app.hpp"
#include "app/layout.hpp"
#include "editor/document_manager.hpp"
#include "workspace/workspace.hpp"

#include <algorithm>
#include <format>
#include <map>

namespace ed::lsp {

namespace {

constexpr size_t kMaxRows = 5000;

void severity_color(char severity, float& r, float& g, float& b, float& a) {
	a = 1.0f;
	switch (severity) {
	case 'E': r = 1.00f; g = 0.42f; b = 0.42f; break;
	case 'W': r = 0.98f; g = 0.75f; b = 0.14f; break;
	case 'I': r = 0.22f; g = 0.74f; b = 0.97f; break;
	default: r = g = b = a = 0.0f;
	}
}

} // namespace

LocationPanel::LocationPanel(EditorApp& app, std::string title) : app_(app), title_(std::move(title)) {}

LocationPanel::~LocationPanel() {
	if (tree_ != R_INVALID_ID) Rwidget_set_destroy_callback(tree_, nullptr, nullptr);
}

void LocationPanel::ensure_tab() {
	if (tree_ != R_INVALID_ID) return;
	tree_ = Rwidget_create(R_WIDGET_TREE_VIEW);
	Rtree_view_set_activated_callback(tree_, &LocationPanel::on_activated, this);
	// gone with the window: forget the widget then
	Rwidget_set_destroy_callback(tree_, &LocationPanel::on_destroyed, this);
	// its ✕ hides the tab (the tree stays here); the next reveal puts it back
	app_.layout().bottom().keep(tree_, title_);
	app_.layout().bottom().add(tree_, title_);
}

void LocationPanel::on_destroyed(Rid, void* user_data) {
	auto* self = static_cast<LocationPanel*>(user_data);
	self->tree_ = R_INVALID_ID;
	self->rows_.clear();
}

void LocationPanel::set(std::vector<Location> locations, bool reveal) {
	// nothing shown (never made, or its tab closed), nothing to update
	if (!reveal && (tree_ == R_INVALID_ID || !app_.layout().bottom().shown(tree_))) return;
	ensure_tab();
	Rtree_view_clear_items(tree_);
	rows_.clear();
	if (locations.size() > kMaxRows) locations.resize(kMaxRows);

	// grouped by file, files in order of first appearance
	std::map<std::string, std::vector<size_t>> groups;
	std::vector<std::string> order;
	for (size_t i = 0; i < locations.size(); ++i) {
		const std::string key = app_.workspace().relative(locations[i].path);
		auto [it, inserted] = groups.try_emplace(key);
		if (inserted) order.push_back(key);
		it->second.push_back(i);
	}
	for (const std::string& file : order) {
		const auto& indexes = groups[file];
		const std::string header = std::format("{}   {}", file, indexes.size());
		const Rid group = Rtree_view_add_item(tree_, R_INVALID_ID, header.c_str());
		Rtree_item_set_expanded(group, R_TRUE);
		for (size_t index : indexes) {
			rows_.push_back(std::move(locations[index]));
			Location& row = rows_.back();
			std::string text = row.text;
			// one line, trimmed
			std::replace(text.begin(), text.end(), '\n', ' ');
			std::replace(text.begin(), text.end(), '\t', ' ');
			const size_t first = text.find_first_not_of(' ');
			text = first == std::string::npos ? std::string() : text.substr(first);
			if (text.size() > 200) text = text.substr(0, 200) + "…";
			const std::string label = row.severity ? std::format("{}  {}:{}  {}", row.severity, row.line + 1, row.column + 1, text)
												   : std::format("{}:{}  {}", row.line + 1, row.column + 1, text);
			const Rid item = Rtree_view_add_item(tree_, group, label.c_str());
			Rtree_item_set_user_handle(item, &row);
			float r, g, b, a;
			severity_color(row.severity, r, g, b, a);
			if (a > 0.0f) Rtree_item_set_text_color(item, r, g, b, a);
		}
	}
	const std::string title = rows_.empty() ? title_ : std::format("{} ({})", title_, rows_.size());
	app_.layout().bottom().set_title(tree_, title);
	if (reveal) app_.layout().bottom().show(tree_);
}

void LocationPanel::on_activated(Rid, Rid item, void* user_data) {
	auto* self = static_cast<LocationPanel*>(user_data);
	const auto* row = static_cast<const Location*>(Rtree_item_get_user_handle(item));
	if (!row) return;
	self->app_.docs().open_at(row->path, { row->line, row->column }, row->length);
}

} // namespace ed::lsp
