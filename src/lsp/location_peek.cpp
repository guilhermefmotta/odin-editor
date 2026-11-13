#include "lsp/location_peek.hpp"

#include "app/editor_app.hpp"
#include "core/draggable.hpp"
#include "core/files.hpp"
#include "core/raven.hpp"
#include "editor/document_manager.hpp"
#include "workspace/workspace.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <map>

namespace ed::lsp {

namespace {

constexpr size_t kMaxRows = 5000;

std::string lower(std::string s) {
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	return s;
}

std::string one_line(std::string text) {
	std::replace(text.begin(), text.end(), '\n', ' ');
	std::replace(text.begin(), text.end(), '\t', ' ');
	const size_t first = text.find_first_not_of(' ');
	text = first == std::string::npos ? std::string() : text.substr(first);
	if (text.size() > 160) text = text.substr(0, 160) + "…";
	return text;
}

} // namespace

LocationPeek::LocationPeek(EditorApp& app) : app_(app) {}

LocationPeek::~LocationPeek() = default;

bool LocationPeek::build() {
	if (box_ != R_INVALID_ID) return true;
	// over the editor panes: the overlay that holds the find widget
	const Rid find = app_.widget("findwidget");
	const Rid overlay = find != R_INVALID_ID ? Rwidget_get_parent(find) : R_INVALID_ID;
	const std::string path = files::generic(app_.ui_dir() / "panels" / "locations.xml");
	box_ = Rwidget_create_from_xml_file(path.c_str());
	if (box_ == R_INVALID_ID || overlay == R_INVALID_ID) return false;
	Rwidget_add_child(overlay, box_);
	title_ = find_widget(box_, "loc.title");
	count_ = find_widget(box_, "loc.count");
	subject_ = find_widget(box_, "loc.word");
	filter_ = find_widget(box_, "loc.filter");
	tree_ = find_widget(box_, "loc.tree");
	Rwidget_set_event_callback(filter_, &LocationPeek::on_filter_event, this);
	Rtext_input_set_changed_callback(filter_, &LocationPeek::on_filter_changed, this);
	Rtree_view_set_activated_callback(tree_, &LocationPeek::on_activated, this);
	// with the list focused (after a click): Esc still closes, Enter opens
	Rwidget_set_event_callback(tree_, [](Rid, const REvent* event, void* user_data) -> int {
		auto* self = static_cast<LocationPeek*>(user_data);
		if (event->type != R_EVENT_KEY_DOWN) return R_FALSE;
		if (event->key == R_KEY_ESCAPE) {
			self->hide();
			return R_TRUE;
		}
		if (event->key == R_KEY_ENTER || event->key == R_KEY_KP_ENTER) {
			self->open_selected(false);
			return R_TRUE;
		}
		return R_FALSE;
	}, this);
	Rbutton_set_clicked_callback(find_widget(box_, "loc.close"), &LocationPeek::on_close, this);
	drag_ = std::make_unique<Draggable>(Draggable::Kind::Overlay, box_, std::initializer_list<Rid>{ find_widget(box_, "loc.header") },
		Draggable::Home{ R_HALIGN_CENTER, R_VALIGN_TOP, 0.0f, 56.0f, 0.0f, 0.0f });
	return true;
}

void LocationPeek::show(const std::string& title, const std::string& subject, std::vector<Location> locations) {
	if (!build()) return;
	if (locations.size() > kMaxRows) locations.resize(kMaxRows);
	all_ = std::move(locations);
	std::string upper = title;
	std::transform(upper.begin(), upper.end(), upper.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
	set_text(title_, upper);
	set_text(subject_, subject);
	Rtext_input_set_text(filter_, "");
	if (Document* doc = app_.docs().current()) return_focus_ = doc->editor();
	fill();
	set_visible(box_, true);
	drag_->restore();
	visible_ = true;
	Rwidget_focus(filter_);
}

void LocationPeek::hide() {
	if (!visible_) return;
	visible_ = false;
	set_visible(box_, false);
	if (return_focus_ != R_INVALID_ID && Rwidget_is_valid(return_focus_)) Rwidget_focus(return_focus_);
}

void LocationPeek::fill() {
	const char* raw = Rtext_input_get_text(filter_);
	const std::string query = lower(raw ? raw : "");
	Rtree_view_clear_items(tree_);
	rows_.clear();
	row_locations_.clear();
	// grouped by file, files in order of first appearance
	std::map<std::string, std::vector<const Location*>> groups;
	std::vector<std::string> order;
	for (const Location& l : all_) {
		const std::string file = app_.workspace().relative(l.path);
		if (!query.empty() && lower(file).find(query) == std::string::npos && lower(l.text).find(query) == std::string::npos) continue;
		auto [it, inserted] = groups.try_emplace(file);
		if (inserted) order.push_back(file);
		it->second.push_back(&l);
	}
	size_t shown = 0;
	for (const std::string& file : order) {
		const auto& list = groups[file];
		const Rid group = Rtree_view_add_item(tree_, R_INVALID_ID, std::format("{}   {}", file, list.size()).c_str());
		Rtree_item_set_icon(group, app_.icons().for_file(file), 0, 0, 1, 1);
		Rtree_item_set_expanded(group, R_TRUE);
		for (const Location* l : list) {
			const Rid item = Rtree_view_add_item(tree_, group, std::format("{:>5}   {}", l->line + 1, one_line(l->text)).c_str());
			rows_.push_back(item);
			row_locations_.push_back(l);
			++shown;
		}
	}
	set_text(count_, query.empty() ? std::to_string(all_.size()) : std::format("{} / {}", shown, all_.size()));
	if (!rows_.empty()) {
		Rtree_view_set_selected_item(tree_, rows_.front());
		Rtree_view_scroll_to_item(tree_, rows_.front());
	}
}

void LocationPeek::move(int delta) {
	if (rows_.empty()) return;
	const Rid selected = Rtree_view_get_selected_item(tree_);
	int index = 0;
	for (size_t i = 0; i < rows_.size(); ++i) {
		if (rows_[i] == selected) index = static_cast<int>(i);
	}
	index = std::clamp(index + delta, 0, static_cast<int>(rows_.size()) - 1);
	Rtree_view_set_selected_item(tree_, rows_[static_cast<size_t>(index)]);
	Rtree_view_scroll_to_item(tree_, rows_[static_cast<size_t>(index)]);
}

void LocationPeek::open_selected(bool other_pane) {
	const Rid selected = Rtree_view_get_selected_item(tree_);
	const Location* target = nullptr;
	for (size_t i = 0; i < rows_.size(); ++i) {
		if (rows_[i] == selected) target = row_locations_[i];
	}
	// a file row: its first place
	if (!target && selected != R_INVALID_ID) {
		for (size_t i = 0; i < rows_.size(); ++i) {
			if (Rtree_item_get_parent(rows_[i]) == selected) {
				target = row_locations_[i];
				break;
			}
		}
	}
	if (!target) return;
	const Location location = *target;
	return_focus_ = R_INVALID_ID; // the opened file takes the keyboard
	hide();
	DocumentManager& docs = app_.docs();
	if (other_pane) {
		if (DocumentManager::kPanes > 1) docs.focus_pane(1 - docs.active_pane());
	}
	docs.open_at(location.path, { location.line, location.column }, location.length);
}

int LocationPeek::on_filter_event(Rid, const REvent* event, void* user_data) {
	auto* self = static_cast<LocationPeek*>(user_data);
	if (event->type != R_EVENT_KEY_DOWN) return R_FALSE;
#ifdef __APPLE__
	const bool mod = (event->modifiers & R_MOD_SUPER) != 0;
#else
	const bool mod = (event->modifiers & R_MOD_CTRL) != 0;
#endif
	switch (event->key) {
	case R_KEY_UP: self->move(-1); return R_TRUE;
	case R_KEY_DOWN: self->move(+1); return R_TRUE;
	case R_KEY_PAGE_UP: self->move(-10); return R_TRUE;
	case R_KEY_PAGE_DOWN: self->move(+10); return R_TRUE;
	case R_KEY_ENTER:
	case R_KEY_KP_ENTER: self->open_selected(mod); return R_TRUE;
	case R_KEY_ESCAPE: self->hide(); return R_TRUE;
	default: return R_FALSE;
	}
}

void LocationPeek::on_filter_changed(Rid, const char*, void* user_data) { static_cast<LocationPeek*>(user_data)->fill(); }

void LocationPeek::on_activated(Rid, Rid, void* user_data) { static_cast<LocationPeek*>(user_data)->open_selected(false); }

void LocationPeek::on_close(Rid, void* user_data) { static_cast<LocationPeek*>(user_data)->hide(); }

} // namespace ed::lsp
