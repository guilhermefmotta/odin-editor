#include "claude/folder_picker.hpp"

#include "app/editor_app.hpp"
#include "claude/claude_model.hpp"
#include "core/files.hpp"
#include "core/process.hpp"
#include "core/modal_panel.hpp"
#include "core/raven.hpp"
#include "features/palette.hpp"
#include "workspace/workspace.hpp"

#include <algorithm>

namespace ed::claude {

namespace {

// "~/dev/git-crab" for paths under the home folder
std::string shown_path(const fs::path& path) {
	const std::string p = files::generic(path), home = files::generic(files::home());
	if (!home.empty() && p.size() > home.size() && p.compare(0, home.size(), home) == 0 && p[home.size()] == '/') return "~" + p.substr(home.size());
	return p;
}

} // namespace

FolderPicker::FolderPicker(EditorApp& app) : app_(app) {}

FolderPicker::~FolderPicker() = default;

bool FolderPicker::build() {
	if (panel_) return true;
	const Rid find = app_.widget("findwidget");
	const Rid overlay = find != R_INVALID_ID ? Rwidget_get_parent(find) : R_INVALID_ID;
	if (overlay == R_INVALID_ID) return false;
	panel_ = std::make_unique<ModalPanel>(overlay, files::generic(app_.ui_dir()), "New Claude Session: where?", "sparkle", "claude.folder");
	const std::string xml = files::generic(app_.ui_dir() / "panels" / "claude_folder.xml");
	const Rid page = Rwidget_create_from_xml_file(xml.c_str());
	if (page == R_INVALID_ID) return false;
	Rwidget_add_child(panel_->content(), page);
	Rslot_set_fill(page, 1.0f);
	filter_ = find_widget(page, "folder.filter");
	list_ = find_widget(page, "folder.list");
	path_ = find_widget(page, "folder.path");
	browse_ = find_widget(page, "folder.browse");
	Rwidget_set_event_callback(filter_, &FolderPicker::on_filter_event, this);
	Rtext_input_set_changed_callback(filter_, &FolderPicker::on_filter_changed, this);
	Rlist_view_set_activated_callback(list_, &FolderPicker::on_activated, this);
	Rlist_view_set_selection_changed_callback(list_, &FolderPicker::on_selection, this);
	if (browse_ != R_INVALID_ID) Rbutton_set_clicked_callback(browse_, &FolderPicker::on_browse, this);
	panel_->on_open = [this] {
		Rwidget_focus(filter_);
		Rtext_input_select_all(filter_);
	};
	return true;
}

void FolderPicker::open(std::vector<fs::path> candidates, std::function<void(fs::path)> chosen) {
	if (!build()) {
		app_.status("Claude: cannot show the folder picker.");
		return;
	}
	candidates_.clear();
	std::error_code error;
	for (const fs::path& c : candidates) {
		// a remote folder (ssh://, wsl://) is not on this disk: kept as it is (its session runs there)
		if (c.empty() || (!is_remote_cwd(c) && !fs::is_directory(c, error))) continue;
		if (std::any_of(candidates_.begin(), candidates_.end(), [&](const fs::path& d) { return same_folder(files::generic(d), files::generic(c)); }))
			continue;
		candidates_.push_back(c);
	}
	chosen_ = std::move(chosen);
	Rtext_input_set_text(filter_, "");
	panel_->open();
	fill();
}

void FolderPicker::fill() {
	const char* raw = Rtext_input_get_text(filter_);
	const std::string query = raw ? raw : "";
	struct Hit {
		size_t index;
		int score;
	};
	std::vector<Hit> hits;
	for (size_t i = 0; i < candidates_.size(); ++i) {
		if (query.empty()) {
			hits.push_back({ i, 0 });
			continue;
		}
		const int name = Palette::fuzzy_score(query, candidates_[i].filename().string());
		const int path = Palette::fuzzy_score(query, files::generic(candidates_[i]));
		const int score = std::max(name >= 0 ? name + 40 : -1, path);
		if (score >= 0) hits.push_back({ i, score });
	}
	if (!query.empty()) std::stable_sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) { return a.score > b.score; });
	shown_.clear();
	texts_.clear();
	for (const Hit& h : hits) {
		const fs::path& p = candidates_[h.index];
		texts_.push_back(p.filename().string() + "   ·   " + shown_path(p.parent_path()));
		shown_.push_back(h.index);
	}
	Rlist_view_set_virtual_items(list_, static_cast<int>(texts_.size()), &FolderPicker::on_item_text, this);
	if (!texts_.empty()) {
		Rlist_view_set_selected(list_, 0);
		Rlist_view_scroll_to_item(list_, 0);
	}
	show_selected();
}

void FolderPicker::show_selected() {
	const int index = Rlist_view_get_selected(list_);
	if (index < 0 || index >= static_cast<int>(shown_.size())) {
		set_text(path_, candidates_.empty() ? "No recent folder: Browse… picks one." : "No folder matches.");
		return;
	}
	set_text(path_, shown_path(candidates_[shown_[static_cast<size_t>(index)]]));
}

void FolderPicker::move(int delta) {
	const int count = static_cast<int>(shown_.size());
	if (count == 0) return;
	const int index = std::clamp(Rlist_view_get_selected(list_) + delta, 0, count - 1);
	Rlist_view_set_selected(list_, index);
	Rlist_view_scroll_to_item(list_, index);
	show_selected();
}

void FolderPicker::choose(const fs::path& folder) {
	panel_->close();
	auto chosen = chosen_;
	if (chosen) post_ui([chosen, folder] { chosen(folder); });
}

void FolderPicker::accept() {
	const int index = Rlist_view_get_selected(list_);
	if (index < 0 || index >= static_cast<int>(shown_.size())) return;
	choose(candidates_[shown_[static_cast<size_t>(index)]]);
}

const char* FolderPicker::on_item_text(Rid, int index, void* user_data) {
	auto* self = static_cast<FolderPicker*>(user_data);
	return index >= 0 && index < static_cast<int>(self->texts_.size()) ? self->texts_[static_cast<size_t>(index)].c_str() : "";
}

int FolderPicker::on_filter_event(Rid, const REvent* event, void* user_data) {
	auto* self = static_cast<FolderPicker*>(user_data);
	if (event->type != R_EVENT_KEY_DOWN) return R_FALSE;
	switch (event->key) {
	case R_KEY_UP: self->move(-1); return R_TRUE;
	case R_KEY_DOWN: self->move(+1); return R_TRUE;
	case R_KEY_PAGE_UP: self->move(-10); return R_TRUE;
	case R_KEY_PAGE_DOWN: self->move(+10); return R_TRUE;
	case R_KEY_ENTER:
	case R_KEY_KP_ENTER: self->accept(); return R_TRUE;
	case R_KEY_ESCAPE: self->panel_->close(); return R_TRUE;
	default: return R_FALSE;
	}
}

void FolderPicker::on_filter_changed(Rid, const char*, void* user_data) { static_cast<FolderPicker*>(user_data)->fill(); }

void FolderPicker::on_activated(Rid, int, void* user_data) { static_cast<FolderPicker*>(user_data)->accept(); }

void FolderPicker::on_selection(Rid, int, void* user_data) { static_cast<FolderPicker*>(user_data)->show_selected(); }

void FolderPicker::on_browse(Rid, void* user_data) {
	auto* self = static_cast<FolderPicker*>(user_data);
	self->panel_->close();
	auto chosen = self->chosen_;
	self->app_.workspace().ask_path(Workspace::Ask::Folder, "Start the Claude session in", [chosen](fs::path folder) {
		if (chosen && !folder.empty()) chosen(folder);
	});
}

} // namespace ed::claude
