#include "workspace/workspace_start.hpp"

#include "app/editor_app.hpp"
#include "core/files.hpp"
#include "core/log.hpp"
#include "core/modal_panel.hpp"
#include "core/raven.hpp"
#include "core/rich_list.hpp"
#include "session/sessions.hpp"
#include "workspace/workspace_list.hpp"
#include "workspace/workspaces_panel.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <format>

namespace ed {

namespace {

// the home folder as "~"
std::string pretty(const std::string& path) {
	const std::string home = files::generic(files::home());
	if (!home.empty() && path.size() >= home.size() && path.compare(0, home.size(), home) == 0) return "~" + path.substr(home.size());
	return path;
}

std::string input_text(Rid input) {
	const char* raw = input != R_INVALID_ID ? Rtext_input_get_text(input) : nullptr;
	return raw ? std::string(raw) : std::string();
}

} // namespace

WorkspaceStart::WorkspaceStart(EditorApp& app) : Module(app) {}
WorkspaceStart::~WorkspaceStart() { *alive_ = false; }

void WorkspaceStart::init() {
	app_.commands().add("workspace.open", "Workspace: Open Workspace\xE2\x80\xA6", "", [this] {
		if (!show()) app_.sessions().show_start_screen();
	});
}

bool WorkspaceStart::build() {
	if (modal_) return root_ != R_INVALID_ID;
	const Rid find = app_.widget("findwidget");
	const Rid overlay = find != R_INVALID_ID ? Rwidget_get_parent(find) : R_INVALID_ID;
	if (overlay == R_INVALID_ID) return false;
	modal_ = std::make_unique<ModalPanel>(overlay, files::generic(app_.ui_dir()), "Workspaces", "folder", "wsstart.content");
	modal_->set_size_policy("workspace-start", 0.46f, 0.56f);
	root_ = Rwidget_create_from_xml_file(files::generic(app_.ui_dir() / "panels" / "workspace_start.xml").c_str());
	if (root_ == R_INVALID_ID) return false;
	Rwidget_add_child(modal_->content(), root_);
	Rslot_set_fill(root_, 1.0f);
	filter_ = find_widget(root_, "wsstart.filter");
	count_ = find_widget(root_, "wsstart.count");

	list_ = std::make_unique<RichList>();
	list_->set_empty_text("No workspace matches.");
	if (const Rid box = find_widget(root_, "wsstart.list"); box != R_INVALID_ID) {
		Rwidget_add_child(box, list_->widget());
		Rslot_set_fill(list_->widget(), 1.0f);
	}
	list_->on_activate = [this](int) { post_ui([this] { open_selected(); }); };

	auto on_button = [](Rid button, void* user_data) {
		auto* self = static_cast<WorkspaceStart*>(user_data);
		const bool is_new = button == find_widget(self->root_, "wsstart.new");
		const bool manage = button == find_widget(self->root_, "wsstart.manage");
		post_ui([self, is_new, manage] {
			if (is_new) self->new_workspace();
			else if (manage) {
				if (self->modal_) self->modal_->close();
				self->app_.commands().run("workspace.manage");
			} else self->open_selected();
		});
	};
	for (const char* name : { "wsstart.new", "wsstart.manage", "wsstart.open" })
		if (const Rid b = find_widget(root_, name); b != R_INVALID_ID) Rbutton_set_clicked_callback(b, on_button, this);

	if (filter_ != R_INVALID_ID) {
		Rtext_input_set_changed_callback(filter_, [](Rid, const char*, void* user_data) {
			auto* self = static_cast<WorkspaceStart*>(user_data);
			if (!self->filling_) self->fill();
		}, this);
		// the arrows move the list from the filter, Enter opens
		Rwidget_set_event_callback(filter_, [](Rid, const REvent* event, void* user_data) -> int {
			auto* self = static_cast<WorkspaceStart*>(user_data);
			if (event->type != R_EVENT_KEY_DOWN || !self->list_) return R_FALSE;
			if (event->key == R_KEY_UP || event->key == R_KEY_DOWN) {
				const int count = static_cast<int>(self->list_->size());
				if (count > 0) self->list_->select(std::clamp(self->list_->selected() + (event->key == R_KEY_UP ? -1 : 1), 0, count - 1), true);
				return R_TRUE;
			}
			if (event->key == R_KEY_ENTER || event->key == R_KEY_KP_ENTER) {
				post_ui([self] { self->open_selected(); });
				return R_TRUE;
			}
			return R_FALSE;
		}, this);
	}
	modal_->on_open = [this] {
		if (filter_ != R_INVALID_ID) Rwidget_focus(filter_);
	};
	return true;
}

bool WorkspaceStart::show() {
	if (app_.workspaces().list().items.empty()) return false;
	if (!build()) return false;
	filling_ = true;
	if (filter_ != R_INVALID_ID) Rtext_input_set_text(filter_, "");
	filling_ = false;
	fill();
	const std::string& active = app_.workspaces().active_id();
	if (!active.empty()) list_->select_key(active);
	if (list_->selected() < 0 && list_->size() > 0) list_->select(0);
	modal_->open();
	std::fprintf(stderr, "wsstart: shown (%zu workspaces)\n", ids_.size());
	return true;
}

void WorkspaceStart::fill() {
	if (!list_) return;
	const wslist::List& list = app_.workspaces().list();
	const std::string query = input_text(filter_);
	std::vector<RichList::Row> rows;
	ids_.clear();
	for (const wslist::Entry& e : list.items) {
		if (!wslist::matches(e, query)) continue;
		RichList::Row row;
		row.key = e.id;
		RichList::Seg name;
		name.text = e.name;
		name.bold = true;
		row.line1.push_back(name);
		RichList::Seg folders;
		folders.text = "  " + wslist::folders_line(e);
		folders.tone = RichList::Tone::Dim;
		folders.fill = true;
		row.line1.push_back(folders);
		// its AI sessions: running now, else the session tabs it had when it was left
		const wslist::Activity act = app_.sessions().activity_of(e.id);
		std::string sessions = wslist::sessions_line(act);
		if (sessions.empty() && !e.sessions.empty()) sessions = std::format("{} session{}", e.sessions.size(), e.sessions.size() == 1 ? "" : "s");
		if (!sessions.empty()) {
			RichList::Seg s;
			s.text = sessions;
			s.right = true;
			s.tone = act.waiting > 0 || act.stuck > 0 ? RichList::Tone::Warning : act.working > 0 ? RichList::Tone::Accent : RichList::Tone::Dim;
			row.line1.push_back(s);
		}
		if (e.id == list.active) {
			RichList::Seg last;
			last.text = "Last";
			last.chip = true;
			last.right = true;
			last.tone = RichList::Tone::Accent;
			last.tip = "The workspace this window showed last";
			row.line1.push_back(last);
		}
		std::string where;
		for (const std::string& r : e.roots) where += (where.empty() ? "" : "  \xC2\xB7  ") + pretty(r);
		RichList::Seg path;
		path.text = where.empty() ? "No folder" : where;
		path.tone = RichList::Tone::Faint;
		path.fill = true;
		path.size = -1.0f;
		row.line2.push_back(path);
		rows.push_back(std::move(row));
		ids_.push_back(e.id);
	}
	list_->set_rows(std::move(rows));
	if (list_->selected() < 0 && list_->size() > 0) list_->select(0);
	if (count_ != R_INVALID_ID) {
		const size_t all = list.items.size();
		set_text(count_, ids_.size() == all ? std::format("{} workspace{}", all, all == 1 ? "" : "s") : std::format("{} of {}", ids_.size(), all));
	}
}

void WorkspaceStart::open_selected() {
	if (!list_ || !modal_ || !modal_->visible()) return;
	const int at = list_->selected();
	if (at < 0 || static_cast<size_t>(at) >= ids_.size()) return;
	const std::string id = ids_[static_cast<size_t>(at)];
	modal_->close();
	log::info("workspace start: open " + id);
	app_.workspaces().activate(id);
}

void WorkspaceStart::new_workspace() {
	if (modal_) modal_->close();
	app_.sessions().show_start_screen();
}

void WorkspaceStart::test(const std::string& what) {
	if (what == "show") {
		show();
	} else if (what == "dump") {
		std::fprintf(stderr, "wsstart: visible=%d rows=%zu selected=%d\n", modal_ && modal_->visible() ? 1 : 0, ids_.size(), list_ ? list_->selected() : -1);
		const wslist::List& list = app_.workspaces().list();
		for (size_t i = 0; i < ids_.size(); ++i)
			if (const wslist::Entry* e = list.find(ids_[i]))
				std::fprintf(stderr, "wsstart: row %zu \"%s\" %s%s\n", i, e->name.c_str(), wslist::folders_line(*e).c_str(), e->id == list.active ? " (last)" : "");
	} else if (what == "open") {
		open_selected();
	} else if (what == "new") {
		new_workspace();
	} else if (what.starts_with("filter:")) {
		if (filter_ != R_INVALID_ID) Rtext_input_set_text(filter_, what.substr(7).c_str());
		fill();
	} else if (what.starts_with("select:")) {
		if (list_) list_->select(std::atoi(what.substr(7).c_str()), true);
	}
}

} // namespace ed
