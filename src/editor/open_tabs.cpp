#include "editor/open_tabs.hpp"

#include "app/editor_app.hpp"
#include "core/files.hpp"
#include "core/modal_panel.hpp"
#include "core/raven.hpp"
#include "editor/document_manager.hpp"
#include "workspace/workspace.hpp"

#include <algorithm>
#include <cctype>
#include <format>

namespace ed {

namespace {

std::string lower(std::string s) {
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	return s;
}

#ifdef __APPLE__
constexpr Ruint kMod = R_MOD_SUPER;
#else
constexpr Ruint kMod = R_MOD_CTRL;
#endif

} // namespace

OpenTabs::OpenTabs(EditorApp& app, Rid overlay) : app_(app) {
	modal_ = std::make_unique<ModalPanel>(overlay, files::generic(app_.ui_dir()), "Open Tabs", "files", "tabs.content");
}

OpenTabs::~OpenTabs() = default;

bool OpenTabs::build() {
	if (root_ != R_INVALID_ID) return true;
	const std::string path = files::generic(app_.ui_dir() / "panels" / "open_tabs.xml");
	root_ = Rwidget_create_from_xml_file(path.c_str());
	if (root_ == R_INVALID_ID) return false;
	Rwidget_add_child(modal_->content(), root_);
	Rslot_set_fill(root_, 1.0f);
	filter_ = Rwidget_find(root_, "tabs.filter");
	list_ = Rwidget_find(root_, "tabs.list");
	count_ = Rwidget_find(root_, "tabs.count");
	Rtext_input_set_changed_callback(filter_, &OpenTabs::on_filter, this);
	Rwidget_set_event_callback(filter_, &OpenTabs::on_key, this);
	Rwidget_set_event_callback(list_, &OpenTabs::on_key, this);
	Rlist_view_set_activated_callback(list_, &OpenTabs::on_activated, this);
	modal_->on_open = [this] {
		Rwidget_focus(filter_);
		Rtext_input_select_all(filter_);
	};
	return true;
}

void OpenTabs::open() {
	if (!build()) return;
	Rtext_input_set_text(filter_, "");
	collect();
	fill();
	// the tab in front is first: Enter right away goes back to the one before (like Ctrl+Tab)
	if (shown_.size() > 1) Rlist_view_set_selected(list_, 1);
	modal_->open();
}

void OpenTabs::collect() {
	all_.clear();
	DocumentManager& docs = app_.docs();
	const std::vector<Rid> tabs = docs.tabs_by_recency(); // a copy: closing changes the list
	for (Rid content : tabs) {
		const int pane = docs.pane_of_tab(content);
		if (pane < 0) continue;
		Row row;
		row.content = content;
		std::string name, folder;
		bool dirty = false;
		if (const Document* doc = docs.find_editor(content)) {
			name = doc->name();
			dirty = doc->modified();
			if (!doc->untitled()) {
				const fs::path parent = doc->path().parent_path();
				std::error_code error;
				const bool at_root = fs::equivalent(parent, app_.workspace().folder(), error);
				folder = at_root ? std::string() : app_.workspace().relative(parent);
			}
		} else {
			// an agent session, a diff, a viewer: its tab's title
			name = Rtab_view_get_tab_title(docs.pane(pane).tabs, content);
		}
		row.text = std::format("{}{}{}{}", dirty ? "● " : "   ", name, folder.empty() ? "" : "      " + folder,
			pane > 0 ? std::format("      · pane {}", pane + 1) : std::string());
		row.search = lower(name + " " + folder);
		all_.push_back(std::move(row));
	}
}

void OpenTabs::fill() {
	const char* raw = Rtext_input_get_text(filter_);
	const std::string query = lower(raw ? raw : "");
	shown_.clear();
	Rlist_view_clear_items(list_);
	for (size_t i = 0; i < all_.size(); ++i) {
		if (!query.empty() && all_[i].search.find(query) == std::string::npos) continue;
		shown_.push_back(i);
		Rlist_view_add_item(list_, all_[i].text.c_str());
	}
	set_text(count_, query.empty() ? std::format("{} tabs", all_.size()) : std::format("{} of {} tabs", shown_.size(), all_.size()));
	if (!shown_.empty()) Rlist_view_set_selected(list_, 0);
}

Rid OpenTabs::selected_content() const {
	const int index = Rlist_view_get_selected(list_);
	if (index < 0 || index >= static_cast<int>(shown_.size())) return R_INVALID_ID;
	return all_[shown_[static_cast<size_t>(index)]].content;
}

void OpenTabs::move(int delta) {
	if (shown_.empty()) return;
	const int index = std::clamp(Rlist_view_get_selected(list_) + delta, 0, static_cast<int>(shown_.size()) - 1);
	Rlist_view_set_selected(list_, index);
	Rlist_view_scroll_to_item(list_, index);
}

void OpenTabs::activate() {
	const Rid content = selected_content();
	if (content == R_INVALID_ID) return;
	modal_->close();
	app_.docs().show_tab(content);
}

void OpenTabs::close_selected() {
	const Rid content = selected_content();
	if (content == R_INVALID_ID) return;
	const int index = Rlist_view_get_selected(list_);
	if (!app_.docs().close_tab(content)) return; // kept: unsaved edits
	collect();
	fill();
	if (!shown_.empty()) Rlist_view_set_selected(list_, std::min(index, static_cast<int>(shown_.size()) - 1));
	Rwidget_focus(filter_);
}

int OpenTabs::on_key(Rid, const REvent* event, void* user_data) {
	auto* self = static_cast<OpenTabs*>(user_data);
	if (event->type != R_EVENT_KEY_DOWN) return R_FALSE;
	switch (event->key) {
	case R_KEY_UP: self->move(-1); return R_TRUE;
	case R_KEY_DOWN: self->move(+1); return R_TRUE;
	case R_KEY_PAGE_UP: self->move(-10); return R_TRUE;
	case R_KEY_PAGE_DOWN: self->move(+10); return R_TRUE;
	case R_KEY_ENTER:
	case R_KEY_KP_ENTER: self->activate(); return R_TRUE;
	case R_KEY_ESCAPE: self->modal_->close(); return R_TRUE;
	case R_KEY_DELETE: self->close_selected(); return R_TRUE;
	case R_KEY_W:
		if (event->modifiers & kMod) {
			self->close_selected();
			return R_TRUE;
		}
		return R_FALSE;
	default: return R_FALSE;
	}
}

void OpenTabs::on_filter(Rid, const char*, void* user_data) { static_cast<OpenTabs*>(user_data)->fill(); }

void OpenTabs::on_activated(Rid, int, void* user_data) { static_cast<OpenTabs*>(user_data)->activate(); }

} // namespace ed
