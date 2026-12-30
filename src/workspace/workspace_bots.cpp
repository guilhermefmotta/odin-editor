#include "workspace/workspace_bots.hpp"

#include "activity/activity_hub.hpp"
#include "app/editor_app.hpp"
#include "core/files.hpp"
#include "core/toast.hpp"
#include "session/text_fit.hpp"
#include "team/team.hpp"
#include "workspace/workspaces_panel.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <system_error>

namespace ed {

namespace {

std::string esc(std::string_view text) {
	std::string out;
	out.reserve(text.size());
	for (const char c : text) {
		switch (c) {
		case '&': out += "&amp;"; break;
		case '<': out += "&lt;"; break;
		case '>': out += "&gt;"; break;
		case '"': out += "&quot;"; break;
		case '\n': out += "&#10;"; break;
		default: out += c;
		}
	}
	return out;
}


// one line of the sidebar, cut with an ellipsis (a label alone clips in the middle of a letter)
std::string fitted(Rid label, const std::string& text) {
	float x = 0, y = 0, w = 0, h = 0;
	if (label != R_INVALID_ID) Rwidget_get_rect(label, &x, &y, &w, &h);
	if (w <= 0.0f) return text; // not laid out yet: fitted right after (WorkspaceBots::add)
	return session::ellipsize_end(text, w, [](std::string_view piece) {
		float pw = 0, ph = 0;
		const Rid font = Rtheme_get_font() != R_INVALID_ID ? Rtheme_get_font() : Rfont_get_default();
		Rfont_measure_text(font, 11.0f, std::string(piece).c_str(), &pw, &ph);
		return pw;
	});
}

const char* const kTones[] = { "t-amber", "t-red", "t-emerald", "t-cyan", "dim" };

} // namespace

WorkspaceBots::WorkspaceBots(EditorApp& app, WorkspacesPanel& panel) : app_(app), panel_(panel) {}

WorkspaceBots::~WorkspaceBots() {
	*alive_ = false;
	if (menu_ != R_INVALID_ID && Ris_initialized()) Rwidget_destroy(menu_);
}

int64_t WorkspaceBots::now() {
	return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

void WorkspaceBots::init() {
	auto& c = app_.commands();
	c.add("workspaces.next_needs_you", "Go to Next Needs You (a bot waiting for you, in any workspace)", "Mod+Alt+N", [this] { next_needs_you(); });
	c.add("workspaces.plus_menu", "Workspaces: New\xE2\x80\xA6 (Workspace, Session, Bot)", "", [this] { open_plus_menu(); });
	// the rows follow the model (one batch, one look); the elapsed times every few seconds
	listener_ = app_.activity().model().subscribe([this] {
		if (!change_timer_.active()) change_timer_.start(0.05, false, [this] { model_changed(); });
	});
	tick_.start(5.0, true, [this] { model_changed(); });
	// the title bar's Activity pill: a right click opens Team… / New Bot… / Bots Board…
	if (const Rid pill = app_.widget("tb.activity"); pill != R_INVALID_ID) Rwidget_set_event_callback(pill, &WorkspaceBots::on_pill_event, this);
}

void WorkspaceBots::shutdown() {
	*alive_ = false;
	tick_.cancel();
	change_timer_.cancel();
	fit_timer_.cancel();
	if (listener_ >= 0) app_.activity().model().unsubscribe(listener_);
	listener_ = -1;
}

// ---- the rows ----

wsbots::Block WorkspaceBots::block(const std::string& workspace) const {
	return wsbots::block_of(app_.activity().model().of_workspace(workspace), now(), show_idle_.contains(workspace));
}

bool WorkspaceBots::open(const wslist::Entry& w, bool current) const { return wsbots::expanded(w.bots, current, app_.activity().model().counts(w.id)); }

std::string WorkspaceBots::signature(const wslist::Entry& w, bool current) const {
	return std::format("{}{}", open(w, current) ? "+" : "-", wsbots::structure(block(w.id)));
}

void WorkspaceBots::begin() {
	shown_.clear();
	bindings_.clear();
}

std::string WorkspaceBots::disclosure(const wslist::Entry& w, bool current) const {
	const wsbots::Block b = block(w.id);
	if (b.rows.empty() && b.idle == 0) return {};
	return open(w, current) ? "\xE2\x96\xBE" : "\xE2\x96\xB8"; // ▾ ▸
}

WorkspaceBots::Binding& WorkspaceBots::bind(const std::string& workspace, const std::string& id, int what) {
	bindings_.push_back({ this, workspace, id, what, R_INVALID_ID });
	return bindings_.back();
}

void WorkspaceBots::add(Rid list, Rid row, const wslist::Entry& w, bool current) {
	WsUi& ui = shown_[w.id];
	ui.signature = signature(w, current);
	ui.rows.clear();
	if (row != R_INVALID_ID) {
		if (const Rid fold = Rwidget_find(row, "ws.fold"); fold != R_INVALID_ID)
			Rbutton_set_clicked_callback(fold, &WorkspaceBots::on_clicked, &bind(w.id, {}, 2));
	}
	if (list == R_INVALID_ID || !open(w, current)) return;
	const wsbots::Block b = block(w.id);
	const std::string close_icon = esc(files::generic(app_.ui_dir() / "icons" / "close.svg"));
	for (const wsbots::Row& r : b.rows) {
		const bool face = !r.mascot.empty();
		std::string engines; // of a session on several: one row, a badge each
		for (const std::string& e : r.engines)
			engines += std::format(R"(<Border Class="chip" Padding="4,0" Slot.VAlign="Center"><Label Class="dim" FontSize="9" Wrap="false">{}</Label></Border>)", esc(e));
		const std::string xml = std::format(
			// columns: the face under the workspace's dot, the name and its work under the workspace's name, the
			// state at the right edge. Two lines, so neither the name nor the work is cut by the other
			R"xml(<HBox Spacing="6" Slot.Padding="40,4,8,4" Tooltip="{0}">
				<VBox Width="22" Slot.VAlign="Center">
					<Image Name="img" Width="22" Height="22" Slot.HAlign="Center" Visibility="{1}"/>
					<Label FontSize="14" Slot.HAlign="Center" Visibility="{2}">{3}</Label>
				</VBox>
				<VBox Slot.Fill="1" Slot.VAlign="Center" Spacing="1">
					<HBox Spacing="6">
						<Label FontSize="12" Wrap="false" Slot.Fill="1" Slot.VAlign="Center">{4}</Label>
						<Border Name="qbox" Class="chip-amber" Padding="4,0" Slot.VAlign="Center" Visibility="Collapsed" Tooltip="Tasks in its queue (Bots Board › Queue)"><Label Name="q" Class="t-amber" FontSize="10"> </Label></Border>
						<Label Name="status" Class="{6}" FontSize="11" Wrap="false" Slot.VAlign="Center">{7}</Label>
						<Image Name="kill" Source="{9}" TintText="true" Width="10" Height="10" Slot.VAlign="Center" Tooltip="{8}"/>
					</HBox>
					<HBox Spacing="4"><Label Name="title" Class="muted" FontSize="11" Wrap="false" Slot.Fill="1" Slot.VAlign="Center">{5}</Label>{10}</HBox>
				</VBox>
			</HBox>)xml",
			esc(r.tip), face ? "Visible" : "Collapsed", face ? "Collapsed" : "Visible", esc(r.emoji.empty() ? std::string("\xE2\x80\xA2") : r.emoji), esc(r.name),
			esc(r.title), r.tone, esc(r.status), r.stoppable ? "Stop " + esc(r.name) : std::string(), close_icon, engines);
		const Rid rid = Rwidget_create_from_xml(xml.c_str(), xml.size());
		if (rid == R_INVALID_ID) continue;
		Rwidget_add_child(list, rid);
		if (face) {
			if (const Rid img = Rwidget_find(rid, "img"); img != R_INVALID_ID) Rimage_set_texture(img, app_.team().texture(r.mascot, r.color));
		}
		RowUi u;
		u.row = rid;
		u.id = r.id;
		u.title = Rwidget_find(rid, "title");
		u.status = Rwidget_find(rid, "status");
		u.kill = Rwidget_find(rid, "kill");
		u.qbox = Rwidget_find(rid, "qbox");
		u.qlabel = Rwidget_find(rid, "q");
		Binding& go = bind(w.id, r.id, 0);
		go.kill = r.stoppable ? u.kill : R_INVALID_ID; // its place kept on every row (the states line up), shown only when it applies
		Rwidget_set_hit_testable(rid, R_TRUE); // a box takes the pointer only when asked
		Rwidget_set_event_callback(rid, &WorkspaceBots::on_row_event, &go); // a click goes to it (a compact row, no button)
		if (u.kill != R_INVALID_ID) Rwidget_set_opacity(u.kill, 0.0f); // shown while the pointer is on its row
		ui.rows.push_back(u);
	}
	if (b.idle > 0 || show_idle_.contains(w.id)) {
		const std::string text = b.idle > 0 ? std::format("+{} idle", b.idle) : std::string("Hide idle");
		const std::string xml = std::format(
			R"(<Button Style="Flat" Tooltip="{}"><Label Class="dim" FontSize="11" Wrap="false" Slot.Padding="60,2,2,3">{}</Label></Button>)",
			b.idle > 0 ? "Open sessions doing nothing now: show them" : "Hide the sessions doing nothing", text);
		if (const Rid rid = Rwidget_create_from_xml(xml.c_str(), xml.size()); rid != R_INVALID_ID) {
			Rwidget_add_child(list, rid);
			Rbutton_set_clicked_callback(rid, &WorkspaceBots::on_clicked, &bind(w.id, {}, 3));
		}
	}
	update_texts(w.id, b);
	// the labels' width is known once they are laid out
	if (!fit_timer_.active()) fit_timer_.start(0.03, false, [this] {
		for (const wslist::Entry& e : panel_.list().items) update_texts(e.id, block(e.id));
	});
}

void WorkspaceBots::update_texts(const std::string& workspace, const wsbots::Block& b) {
	const auto it = shown_.find(workspace);
	if (it == shown_.end()) return;
	for (RowUi& u : it->second.rows) {
		const auto r = std::find_if(b.rows.begin(), b.rows.end(), [&](const wsbots::Row& x) { return x.id == u.id; });
		if (r == b.rows.end() || u.row == R_INVALID_ID || !Rwidget_is_valid(u.row)) continue;
		set_text(u.title, fitted(u.title, r->title));
		set_text(u.status, r->status);
		for (const char* tone : kTones) set_class(u.status, tone, r->tone == tone);
		Rwidget_set_tooltip(u.row, r->tip.c_str());
		// its bot's queue (agentmsg): "☰ 2" on its rows that are not the queued tasks themselves
		const size_t queued = r->state == activity::State::Queued || r->bot_id.empty() ? 0 : app_.team().queue_count(r->bot_id);
		set_visible(u.qbox, queued > 0);
		if (queued > 0) set_text(u.qlabel, std::format("\xE2\x98\xB0 {}", queued));
	}
}

void WorkspaceBots::model_changed() {
	if (!panel_.ready()) return;
	const wslist::List& list = panel_.list();
	bool rebuild = false;
	for (const wslist::Entry& w : list.items) {
		const auto it = shown_.find(w.id);
		if (it == shown_.end() || it->second.signature != signature(w, w.id == list.active)) {
			rebuild = true;
			break;
		}
	}
	if (rebuild) {
		panel_.rebuild_rows();
		return;
	}
	for (const wslist::Entry& w : list.items) update_texts(w.id, block(w.id));
}

void WorkspaceBots::toggle(const std::string& workspace) {
	const wslist::List& list = panel_.list();
	const wslist::Entry* w = list.find(workspace);
	if (!w) return;
	panel_.set_bots_open(workspace, open(*w, workspace == list.active) ? 0 : 1);
}

void WorkspaceBots::act(const std::string& id, const std::string& action) {
	if (id.empty()) return;
	if (!app_.activity().act(id, action)) app_.status("Nothing to {} there now", action == "stop" ? "stop" : "open");
}

void WorkspaceBots::on_clicked(Rid, void* user_data) {
	const Binding b = *static_cast<const Binding*>(user_data); // copied: the rows may be rebuilt
	std::weak_ptr<bool> alive = b.self->alive_;
	post_ui([b, alive] {
		const auto a = alive.lock();
		if (!a || !*a) return;
		WorkspaceBots* self = b.self;
		switch (b.what) {
		case 0: self->act(b.id, "open"); break;
		case 1: self->act(b.id, "stop"); break;
		case 2: self->toggle(b.workspace); break;
		case 3:
			if (!self->show_idle_.erase(b.workspace)) self->show_idle_.insert(b.workspace);
			self->panel_.rebuild_rows();
			break;
		default: break;
		}
	});
}

// a bot's row (no button, so it stays one compact line): a click goes to it, one on its ✕ (shown while
// the pointer is on the row) stops it
int WorkspaceBots::on_row_event(Rid row, const REvent* event, void* user_data) {
	const auto* b = static_cast<const Binding*>(user_data);
	const bool kill = b->kill != R_INVALID_ID && Rwidget_is_valid(b->kill) && Rwidget_get_visibility(b->kill) == R_VISIBLE;
	(void)row;
	if (event->type == R_EVENT_MOUSE_MOVE) {
		if (kill) Rwidget_set_opacity(b->kill, 1.0f);
	} else if (event->type == R_EVENT_MOUSE_LEAVE) {
		if (kill) Rwidget_set_opacity(b->kill, 0.0f);
	} else if (event->type == R_EVENT_MOUSE_DOWN && event->button == R_MOUSE_LEFT) {
		Binding act = *b;
		if (kill) {
			float x = 0, y = 0, w = 0, h = 0;
			Rwidget_get_rect(b->kill, &x, &y, &w, &h);
			constexpr float kSlop = 5.0f; // a 9 px glyph: a little room around it
			if (event->x >= x - kSlop && event->x <= x + w + kSlop && event->y >= y - kSlop && event->y <= y + h + kSlop) act.what = 1;
		}
		on_clicked(R_INVALID_ID, &act);
		return R_TRUE;
	}
	return R_FALSE;
}

// ---- B2e ----

bool WorkspaceBots::front_waiting(const std::string& workspace) {
	app_.activity().flush();
	const std::string id = wsbots::waiting_item(app_.activity().model().of_workspace(workspace));
	if (id.empty()) return false;
	last_jump_ = id;
	return app_.activity().act(id, "open");
}

void WorkspaceBots::next_needs_you() {
	ActivityHub& hub = app_.activity();
	hub.flush();
	std::vector<std::string> order;
	for (const wslist::Entry& w : panel_.list().items) order.push_back(w.id);
	const std::vector<std::string> ids = wsbots::needs_you_order(hub.model(), order);
	if (ids.empty()) {
		app_.status("Nothing needs you now");
		return;
	}
	const std::string id = wsbots::next_after(ids, hub.model(), last_jump_);
	last_jump_ = id;
	const activity::Item* item = hub.model().find(id);
	const bool question = item && item->need == activity::Need::Question; // its dialog too
	if (item && ids.size() > 1) app_.status("Needs you: {} \xC2\xB7 {} ({} waiting)", item->bot_name, item->workspace_name, ids.size());
	hub.act(id, "open");
	if (question) hub.act(id, "answer");
}

// ---- where TEAM & BOTS' buttons went ----

void WorkspaceBots::open_plus_menu() {
	if (menu_ != R_INVALID_ID) Rwidget_destroy(menu_);
	menu_ = Rwidget_create(R_WIDGET_MENU);
	Rwidget_set_action(Rmenu_add_item(menu_, "New Workspace\xE2\x80\xA6"), "workspace.new");
	Rwidget_set_action(Rmenu_add_item(menu_, "New Session"), "ai.new");
	Rmenu_add_separator(menu_);
	Rwidget_set_action(Rmenu_add_item(menu_, "New Bot\xE2\x80\xA6"), "team.new");
	Rwidget_set_action(Rmenu_add_item(menu_, "Team\xE2\x80\xA6"), "team.show");
	float x = 0, y = 0, w = 0, h = 0;
	if (const Rid plus = app_.widget("workspaces.plus"); plus != R_INVALID_ID) Rwidget_get_rect(plus, &x, &y, &w, &h);
	Rmenu_open(menu_, app_.window(), x, y + h);
}

void WorkspaceBots::open_pill_menu(float x, float y) {
	if (menu_ != R_INVALID_ID) Rwidget_destroy(menu_);
	menu_ = Rwidget_create(R_WIDGET_MENU);
	Rwidget_set_action(Rmenu_add_item(menu_, "Activity\xE2\x80\xA6"), "activity.show");
	Rwidget_set_action(Rmenu_add_item(menu_, "Go to Next Needs You"), "workspaces.next_needs_you");
	Rmenu_add_separator(menu_);
	Rwidget_set_action(Rmenu_add_item(menu_, "Team\xE2\x80\xA6"), "team.show");
	Rwidget_set_action(Rmenu_add_item(menu_, "New Bot\xE2\x80\xA6"), "team.new");
	Rwidget_set_action(Rmenu_add_item(menu_, "Bots Board\xE2\x80\xA6"), "board.show");
	Rmenu_open(menu_, app_.window(), x, y);
}

int WorkspaceBots::on_pill_event(Rid pill, const REvent* event, void* user_data) {
	auto* self = static_cast<WorkspaceBots*>(user_data);
	if (event->type != R_EVENT_MOUSE_DOWN || event->button != R_MOUSE_RIGHT) return R_FALSE;
	float x = 0, y = 0, w = 0, h = 0;
	Rwidget_get_rect(pill, &x, &y, &w, &h);
	std::weak_ptr<bool> alive = self->alive_;
	post_ui([self, alive, x, y, h] {
		const auto a = alive.lock();
		if (a && *a) self->open_pill_menu(x, y + h);
	});
	return R_TRUE;
}

// ---- tests ----

void WorkspaceBots::test(const std::string& what) {
	const wslist::List& list = panel_.list();
	auto nth = [&](const std::string& n) -> const wslist::Entry* {
		const size_t i = static_cast<size_t>(std::atoi(n.c_str()));
		return i < list.items.size() ? &list.items[i] : nullptr;
	};
	// "<n>:<row>" -> the item id of that bot row
	auto row_id = [&](const std::string& args) -> std::string {
		const size_t colon = args.find(':');
		const wslist::Entry* w = nth(args.substr(0, colon));
		if (!w || colon == std::string::npos) return {};
		const wsbots::Block b = block(w->id);
		const size_t r = static_cast<size_t>(std::atoi(args.c_str() + colon + 1));
		return r < b.rows.size() ? b.rows[r].id : std::string();
	};
	app_.activity().flush();
	if (what == "dump") {
		for (const wslist::Entry& w : list.items) {
			const bool current = w.id == list.active;
			const wsbots::Block b = block(w.id);
			const auto it = shown_.find(w.id);
			std::fprintf(stderr, "wsbots: ws \"%s\" open=%d stored=%d idle=%d rows=%zu built=%zu%s\n", w.name.c_str(), open(w, current) ? 1 : 0, w.bots, b.idle,
				b.rows.size(), it == shown_.end() ? 0 : it->second.rows.size(), current ? " (active)" : "");
			for (const wsbots::Row& r : b.rows)
				std::fprintf(stderr, "wsbots: row %s \"%s\" \"%s\" | %s | mascot=%s stop=%d queue=%zu\n", activity::state_key(r.state), r.name.c_str(), r.title.c_str(),
					r.status.c_str(), r.mascot.c_str(), r.stoppable ? 1 : 0, r.bot_id.empty() ? 0 : app_.team().queue_count(r.bot_id));
		}
	} else if (what.starts_with("fold:") || what.starts_with("unfold:")) {
		const bool fold = what.starts_with("fold:");
		if (const wslist::Entry* w = nth(what.substr(fold ? 5 : 7))) panel_.set_bots_open(w->id, fold ? 0 : 1);
	} else if (what.starts_with("toggle:")) {
		if (const wslist::Entry* w = nth(what.substr(7))) toggle(w->id);
	} else if (what.starts_with("idle:")) {
		if (const wslist::Entry* w = nth(what.substr(5))) {
			if (!show_idle_.erase(w->id)) show_idle_.insert(w->id);
			panel_.rebuild_rows();
		}
	} else if (what.starts_with("click:")) {
		act(row_id(what.substr(6)), "open");
	} else if (what.starts_with("stop:")) {
		act(row_id(what.substr(5)), "stop");
	} else if (what.starts_with("row:")) {
		if (const wslist::Entry* w = nth(what.substr(4))) {
			const std::string id = w->id;
			const bool fronted = front_waiting(id);
			std::fprintf(stderr, "wsbots: row click fronted=%d\n", fronted ? 1 : 0);
			if (!fronted) panel_.activate(id);
		}
	} else if (what == "next") {
		next_needs_you();
		std::fprintf(stderr, "wsbots: next -> %s\n", last_jump_.c_str());
	} else if (what == "plus") {
		open_plus_menu();
	} else if (what == "pill") {
		const Rid pill = app_.widget("tb.activity");
		float x = 0, y = 0, w = 0, h = 0;
		if (pill != R_INVALID_ID) Rwidget_get_rect(pill, &x, &y, &w, &h);
		open_pill_menu(x, y + h);
	}
}

} // namespace ed
