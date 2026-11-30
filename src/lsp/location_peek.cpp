#include "lsp/location_peek.hpp"
#include "workspace/file_kind_ui.hpp"

#include "app/editor_app.hpp"
#include "core/modal_panel.hpp"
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

LocationPeek::~LocationPeek() { *alive_ = false; }

bool LocationPeek::build() {
	if (panel_) return true;
	// a sheet over the whole window (ModalPanel moves itself to "window.overlay"): free to be
	// dragged over the sidebar, resized from its corner, Esc or a click outside closes it
	const Rid find = app_.widget("findwidget");
	const Rid overlay = find != R_INVALID_ID ? Rwidget_get_parent(find) : R_INVALID_ID;
	if (overlay == R_INVALID_ID) return false;
	panel_ = std::make_unique<ModalPanel>(overlay, files::generic(app_.ui_dir()), "References", "search", "loc.content");
	panel_->set_size_policy("locations", 0.5f, 0.62f);
	const std::string path = files::generic(app_.ui_dir() / "panels" / "locations.xml");
	const Rid page = Rwidget_create_from_xml_file(path.c_str());
	if (page == R_INVALID_ID || panel_->content() == R_INVALID_ID) return false;
	Rwidget_add_child(panel_->content(), page);
	Rslot_set_fill(page, 1.0f);
	filter_ = find_widget(page, "loc.filter");
	tree_ = find_widget(page, "loc.tree");
	Rwidget_set_event_callback(filter_, &LocationPeek::on_filter_event, this);
	Rtext_input_set_changed_callback(filter_, &LocationPeek::on_filter_changed, this);
	Rtree_view_set_activated_callback(tree_, &LocationPeek::on_activated, this);
	Rtree_view_set_selection_changed_callback(tree_, &LocationPeek::on_selection_changed, this);
	// a read-only editor with the place and the lines around it; real line numbers in the margin
	preview_ = Rtext_editor_create(nullptr);
	Rtext_editor_set_read_only(preview_, R_TRUE);
	Rtext_editor_set_line_numbers(preview_, R_FALSE);
	Rtext_editor_set_completion(preview_, R_FALSE);
	Rtext_editor_set_font(preview_, app_.code_font(), app_.config().font_size);
	if (const Rid holder = find_widget(page, "loc.preview"); holder != R_INVALID_ID) {
		Rwidget_add_child(holder, preview_);
		Rslot_set_fill(preview_, 1.0f);
	}
	// with the list focused (after a click): Enter opens (Esc: the sheet's own, from any field)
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
	panel_->on_open = [this] { Rwidget_focus(filter_); };
	return true;
}

bool LocationPeek::visible() const { return panel_ && panel_->visible(); }

void LocationPeek::show(const std::string& title, const std::string& subject, std::vector<Location> locations) {
	if (!build()) return;
	if (locations.size() > kMaxRows) locations.resize(kMaxRows);
	all_ = std::move(locations);
	panel_->set_title(title);
	panel_->set_subtitle(subject);
	Rtext_input_set_text(filter_, "");
	fill();
	panel_->open();
}

void LocationPeek::hide() {
	if (panel_) panel_->close();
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
		const std::string file = l.path.empty() ? std::string("this file") : app_.workspace().relative(l.path);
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
		set_tree_file_kind(group, file);
		Rtree_item_set_expanded(group, R_TRUE);
		for (const Location* l : list) {
			const Rid item = Rtree_view_add_item(tree_, group, std::format("{:>5}   {}", l->line + 1, one_line(l->text)).c_str());
			rows_.push_back(item);
			row_locations_.push_back(l);
			++shown;
		}
	}
	panel_->set_badge(query.empty() ? std::to_string(all_.size()) : std::format("{} / {}", shown, all_.size()));
	if (!rows_.empty()) {
		Rtree_view_set_selected_item(tree_, rows_.front());
		Rtree_view_scroll_to_item(tree_, rows_.front());
	}
	preview_selected();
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
	preview_selected();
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
	hide();
	DocumentManager& docs = app_.docs();
	if (location.path.empty()) {
		// a place in an untitled document: the one the list was opened from
		if (Document* doc = docs.current()) {
			doc->set_cursor({ location.line, location.column });
			doc->scroll_to_line(location.line);
			Rwidget_focus(doc->editor());
		}
		return;
	}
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

void LocationPeek::on_selection_changed(Rid, Rid, void* user_data) { static_cast<LocationPeek*>(user_data)->preview_selected(); }

void LocationPeek::preview_selected() {
	if (preview_ == R_INVALID_ID) return;
	const Rid selected = Rtree_view_get_selected_item(tree_);
	const Location* target = nullptr;
	for (size_t i = 0; i < rows_.size(); ++i) {
		if (rows_[i] == selected || (!target && Rtree_item_get_parent(rows_[i]) == selected)) target = row_locations_[i];
		if (rows_[i] == selected) break;
	}
	if (!target) {
		Rtext_editor_set_text(preview_, "");
		return;
	}
	const Location location = *target;
	// an open file: its text as in the editor (unsaved edits); else the file, read once on a worker
	if (location.path.empty()) {
		// an untitled document: the one the list was opened from
		if (const Document* doc = app_.docs().current()) show_preview(location, std::string(doc->text()));
		return;
	}
	if (const Document* doc = app_.docs().find_path(location.path)) {
		show_preview(location, std::string(doc->text()));
		return;
	}
	const std::string key = files::generic(location.path);
	if (const auto it = texts_.find(key); it != texts_.end()) {
		show_preview(location, *it->second);
		return;
	}
	const int generation = ++preview_generation_;
	run_async([this, alive = alive_, location, key, generation] {
		auto text = std::make_shared<std::string>();
		files::read(location.path, *text);
		post_ui([this, alive, location, key, generation, text] {
			if (!*alive) return;
			texts_[key] = text;
			if (generation == preview_generation_ && visible()) show_preview(location, *text);
		});
	});
}

void LocationPeek::show_preview(const Location& location, const std::string& text) {
	constexpr int kContext = 3; // lines above and below: 7 in all
	// the lines [first, last] of the file
	std::vector<std::string_view> lines;
	size_t start = 0;
	int index = 0;
	const int first = std::max(0, location.line - kContext), last = location.line + kContext;
	while (index <= last && start <= text.size()) {
		const size_t end = text.find('\n', start);
		std::string_view l = std::string_view(text).substr(start, end == std::string::npos ? std::string::npos : end - start);
		if (!l.empty() && l.back() == '\r') l.remove_suffix(1);
		if (index >= first) lines.push_back(l);
		if (end == std::string::npos) break;
		start = end + 1;
		++index;
	}
	std::string snippet;
	for (size_t i = 0; i < lines.size(); ++i) {
		if (i) snippet += '\n';
		snippet += lines[i];
	}
	Rtext_editor_set_text(preview_, snippet.c_str());
	const char* language = Rlanguage_for_file(files::generic(location.path).c_str());
	Rtext_editor_set_language(preview_, language ? language : "");
	// the real line numbers, the place's own brighter
	std::vector<std::string> numbers;
	std::vector<const char*> texts;
	std::vector<uint32_t> colors;
	for (size_t i = 0; i < lines.size(); ++i) {
		const int n = first + static_cast<int>(i) + 1;
		numbers.push_back(std::to_string(n));
		colors.push_back(n - 1 == location.line ? 0x38BDF8u : 0x5B6270u);
	}
	for (const auto& n : numbers) texts.push_back(n.c_str());
	Rtext_editor_set_line_annotations(preview_, texts.data(), colors.data(), static_cast<int>(texts.size()), 6);
	// the place itself, marked
	const int row = location.line - first;
	const int ranges[3] = { row, location.column, location.column + std::max(1, location.length) };
	Rtext_editor_set_highlights(preview_, ranges, 1, 0.22f, 0.74f, 0.97f, 0.28f);
	Rtext_editor_set_cursor(preview_, row, location.column);
}

void LocationPeek::on_filter_changed(Rid, const char*, void* user_data) { static_cast<LocationPeek*>(user_data)->fill(); }

void LocationPeek::on_activated(Rid, Rid, void* user_data) { static_cast<LocationPeek*>(user_data)->open_selected(false); }


} // namespace ed::lsp
