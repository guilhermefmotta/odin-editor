#include "claude/folder_picker.hpp"

#include "app/clone_sheet.hpp"
#include "app/editor_app.hpp"
#include "claude/claude_model.hpp"
#include "core/files.hpp"
#include "core/process.hpp"
#include "core/modal_panel.hpp"
#include "core/raven.hpp"
#include "engine/engine.hpp"
#include "engine/engine_detect.hpp"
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

FolderPicker::~FolderPicker() { *alive_ = false; }

bool FolderPicker::build() {
	if (panel_) return true;
	const Rid find = app_.widget("findwidget");
	const Rid overlay = find != R_INVALID_ID ? Rwidget_get_parent(find) : R_INVALID_ID;
	if (overlay == R_INVALID_ID) return false;
	panel_ = std::make_unique<ModalPanel>(overlay, files::generic(app_.ui_dir()), "New AI Session", "sparkle", "claude.folder");
	const std::string xml = files::generic(app_.ui_dir() / "panels" / "claude_folder.xml");
	const Rid page = Rwidget_create_from_xml_file(xml.c_str());
	if (page == R_INVALID_ID) return false;
	Rwidget_add_child(panel_->content(), page);
	Rslot_set_fill(page, 1.0f);
	filter_ = find_widget(page, "folder.filter");
	list_ = find_widget(page, "folder.list");
	path_ = find_widget(page, "folder.path");
	browse_ = find_widget(page, "folder.browse");
	engines_box_ = find_widget(page, "folder.engines");
	engine_status_ = find_widget(page, "folder.engine.status");
	if (const Rid settings = find_widget(page, "folder.engine.settings"); settings != R_INVALID_ID) {
		Rbutton_set_clicked_callback(settings, [](Rid, void* user_data) {
			auto* self = static_cast<FolderPicker*>(user_data);
			self->panel_->close();
			post_ui([self] { self->app_.commands().run("settings.ai"); });
		}, this);
	}
	Rwidget_set_event_callback(filter_, &FolderPicker::on_filter_event, this);
	Rtext_input_set_changed_callback(filter_, &FolderPicker::on_filter_changed, this);
	Rlist_view_set_activated_callback(list_, &FolderPicker::on_activated, this);
	Rlist_view_set_selection_changed_callback(list_, &FolderPicker::on_selection, this);
	if (browse_ != R_INVALID_ID) Rbutton_set_clicked_callback(browse_, &FolderPicker::on_browse, this);
	if (const Rid clone = find_widget(page, "folder.clone"); clone != R_INVALID_ID) Rbutton_set_clicked_callback(clone, &FolderPicker::on_clone, this);
	panel_->on_open = [this] {
		Rwidget_focus(filter_);
		Rtext_input_select_all(filter_);
	};
	return true;
}

void FolderPicker::open(std::vector<fs::path> candidates, const std::string& engine, std::function<void(fs::path, std::string)> chosen) {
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
	wanted_engine_ = engine;
	Rtext_input_set_text(filter_, "");
	panel_->open();
	fill();
	fill_engines();
	// what is installed: looked up once in the background, the segments say it when it is known
	engine::Detector::get().ensure(engine::Registry::get().profiles(), [this, alive = std::weak_ptr<bool>(alive_)] {
		if (const auto a = alive.lock(); a && *a) fill_engines();
	});
}

void FolderPicker::fill_engines() {
	if (engines_box_ == R_INVALID_ID) return;
	const engine::Registry& registry = engine::Registry::get();
	// the one picked stays picked when the detector's answer comes
	const std::string keep = engines_.selected_id().empty() ? wanted_engine_ : engines_.selected_id();
	engines_ = engine::EnginePicker::make(registry.profiles(), engine::Detector::get().all(), registry.default_id(), keep);
	Rwidget_clear_children(engines_box_);
	segments_.clear();
	segment_buttons_.clear();
	for (size_t i = 0; i < engines_.items().size(); ++i) {
		std::string label;
		for (char c : engines_.label(i)) label += c == '<' ? std::string("&lt;") : c == '&' ? std::string("&amp;") : std::string(1, c);
		const std::string xml = "<Button Style=\"Flat\" Class=\"seg\">" + label + "</Button>";
		const Rid b = Rwidget_create_from_xml(xml.c_str(), xml.size());
		if (b == R_INVALID_ID) continue;
		Rwidget_add_child(engines_box_, b);
		Rwidget_set_tooltip(b, engines_.items()[i].status.c_str());
		segments_.push_back(std::make_unique<Segment>(Segment{ this, static_cast<int>(i) }));
		Rbutton_set_clicked_callback(b, [](Rid, void* user_data) {
			auto* s = static_cast<Segment*>(user_data);
			s->self->engines_.select_index(s->index);
			s->self->show_engine();
			Rwidget_focus(s->self->filter_);
		}, segments_.back().get());
		segment_buttons_.push_back(b);
	}
	show_engine();
}

void FolderPicker::show_engine() {
	for (size_t i = 0; i < segment_buttons_.size(); ++i) set_class(segment_buttons_[i], "active", static_cast<int>(i) == engines_.selected());
	const engine::PickerItem* item = engines_.current();
	if (!item) {
		set_text(engine_status_, " ");
		return;
	}
	std::string line = item->name + (item->is_default ? " (default)" : "") + "  \xC2\xB7  " + item->status;
	if (!item->hint.empty()) line += std::string(item->missing ? "  \xC2\xB7  install: " : "  \xC2\xB7  log in: ") + item->hint;
	set_text(engine_status_, line);
	set_class(engine_status_, "t-amber", !item->hint.empty());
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
	const std::string engine = engines_.selected_id();
	if (chosen) post_ui([chosen, folder, engine] { chosen(folder, engine); });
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
	case R_KEY_TAB:
		// the next engine (Shift: the one before)
		self->engines_.step((event->modifiers & R_MOD_SHIFT) != 0 ? -1 : +1);
		self->show_engine();
		return R_TRUE;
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
	const std::string engine = self->engines_.selected_id();
	self->app_.workspace().ask_path(Workspace::Ask::Folder, "Start the session in", [chosen, engine](fs::path folder) {
		if (chosen && !folder.empty()) chosen(folder, engine);
	});
}

void FolderPicker::on_clone(Rid, void* user_data) {
	auto* self = static_cast<FolderPicker*>(user_data);
	self->panel_->close();
	auto chosen = self->chosen_;
	const std::string engine = self->engines_.selected_id();
	CloneSheet::Request request;
	request.title = "Clone, then Start a Session";
	request.engine = engine;
	request.on_cloned = [chosen, engine](const fs::path& folder) {
		if (chosen && !folder.empty()) chosen(folder, engine);
	};
	EditorApp& app = self->app_;
	post_ui([&app, request] { app.clone_sheet().open(request); });
}

} // namespace ed::claude
