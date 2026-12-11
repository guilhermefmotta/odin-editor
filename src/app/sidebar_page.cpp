#include "app/sidebar_page.hpp"

#include "app/editor_app.hpp"
#include "core/raven.hpp"
#include "workspace/explorer.hpp"
#include "workspace/sidebar_layout.hpp"

#include <format>

namespace ed {

SidebarPage::SidebarPage(EditorApp& app, Rid scope) : app_(app), scope_(scope) {
	if (const Rid holder = Rwidget_find(scope_, "set.sidebar.list"); holder != R_INVALID_ID) {
		Rwidget_add_child(holder, list_.widget());
		Rslot_set_fill(list_.widget(), 1.0f);
	}
	list_.set_grouped(true);
	list_.on_action = [this](int index, const std::string& action) {
		if (index < 1 || static_cast<size_t>(index) > ids_.size() || action != "toggle") return;
		const std::string id = ids_[static_cast<size_t>(index) - 1];
		// after the list's own event (the change draws the list again)
		post_ui([this, id] {
			Explorer& ex = app_.explorer();
			ex.set_panel_hidden(id, !ex.layout().is_hidden(id));
		});
	};
	// the caption row stays first; a panel goes before the row it is dropped on
	list_.can_drag = [this](int index) { return index >= 1 && static_cast<size_t>(index) <= ids_.size(); };
	list_.on_reorder = [this](int from, int to) {
		if (from < 1) return;
		int at = std::max(1, to) - 1;   // before that panel
		if (at > from - 1) --at;        // once the moved one left its place
		const std::string id = ids_[static_cast<size_t>(from) - 1];
		post_ui([this, id, at] {
			app_.explorer().move_panel(id, static_cast<size_t>(std::max(0, at)));
			list_.select_key(id);
		});
	};
	list_.on_key = [this](const REvent& e) {
		if (e.type != R_EVENT_KEY_DOWN || (e.modifiers & R_MOD_ALT) == 0) return false;
		if (e.key == R_KEY_UP) move_selected(-1);
		else if (e.key == R_KEY_DOWN) move_selected(1);
		else return false;
		return true;
	};
	if (const Rid reset = Rwidget_find(scope_, "set.sidebar.reset"); reset != R_INVALID_ID)
		Rbutton_set_clicked_callback(reset, &SidebarPage::on_reset, this);
	// the sidebar changed (here, from a header's menu): the list again
	app_.explorer().on_layout_changed = [this, alive = std::weak_ptr<bool>(alive_)] {
		if (const auto a = alive.lock(); a && *a) fill();
	};
}

// (the explorer may be gone already when the app closes: it is not touched here)
SidebarPage::~SidebarPage() { *alive_ = false; }

void SidebarPage::on_reset(Rid, void* user_data) { static_cast<SidebarPage*>(user_data)->app_.explorer().reset_layout(); }

void SidebarPage::move_selected(int delta) {
	const int row = list_.selected();
	if (row < 1 || static_cast<size_t>(row) > ids_.size()) return;
	const int to = row - 1 + delta;
	if (to < 0 || static_cast<size_t>(to) >= ids_.size()) return;
	const std::string id = ids_[static_cast<size_t>(row) - 1];
	app_.explorer().move_panel(id, static_cast<size_t>(to));
	list_.select_key(id);
}

void SidebarPage::fill() {
	const Explorer& ex = app_.explorer();
	ids_ = ex.layout().arrange(ex.panel_ids());
	std::vector<RichList::Row> rows;
	RichList::Row caption;
	caption.key = "#panels";
	caption.header = true;
	RichList::Seg cap{ "PANELS, TOP TO BOTTOM", RichList::Tone::Dim };
	cap.size = -2.0f;
	caption.line1.push_back(std::move(cap));
	rows.push_back(std::move(caption));
	size_t hidden = 0;
	for (const std::string& id : ids_) {
		const bool shown = !ex.layout().is_hidden(id);
		hidden += shown ? 0 : 1;
		RichList::Row row;
		row.key = id;
		RichList::Seg grip{ "\xE2\xA0\xBF", RichList::Tone::Faint }; // ⠿
		grip.width = 14.0f;
		grip.tip = "Drag to move (\xE2\x8C\xA5\xE2\x86\x91 / \xE2\x8C\xA5\xE2\x86\x93)";
		row.line1.push_back(std::move(grip));
		RichList::Seg title{ ex.panel_title(id), shown ? RichList::Tone::Text : RichList::Tone::Dim };
		title.fill = true;
		row.line1.push_back(std::move(title));
		RichList::Seg sw;
		sw.toggle = true;
		sw.on = shown;
		sw.right = true;
		sw.action = "toggle";
		sw.tip = shown ? "Hide this panel" : "Show this panel";
		row.line1.push_back(std::move(sw));
		RichList::Seg pad{ "", RichList::Tone::Faint };
		pad.width = 14.0f;
		row.line2.push_back(std::move(pad));
		const sidebar::PanelInfo* info = sidebar::builtin(id);
		std::string about = info ? info->description : "An external panel ([[panels]] in editor.toml)";
		if (!shown) about = "Hidden \xC2\xB7 " + about;
		RichList::Seg what{ about, RichList::Tone::Faint };
		what.size = -1.0f;
		what.fill = true;
		row.line2.push_back(std::move(what));
		rows.push_back(std::move(row));
	}
	list_.set_rows(std::move(rows));
	const Rid note = Rwidget_find(scope_, "set.sidebar.note");
	set_text(note, ex.layout().is_default() ? std::string("The default panels, in the default order.")
		: hidden > 0 ? std::format("{} hidden \xC2\xB7 saved in editor.toml ([sidebar])", hidden)
					 : std::string("Saved in editor.toml ([sidebar])"));
	if (const Rid reset = Rwidget_find(scope_, "set.sidebar.reset"); reset != R_INVALID_ID)
		Rwidget_set_enabled(reset, ex.layout().is_default() ? R_FALSE : R_TRUE);
}

} // namespace ed
