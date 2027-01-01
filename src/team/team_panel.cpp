#include "team/team_panel.hpp"

#include "activity/activity_hub.hpp"
#include "app/editor_app.hpp"
#include "core/files.hpp"
#include "core/ui_kit.hpp"
#include "team/squad_dialog.hpp"
#include "team/team.hpp"
#include "workspace/explorer.hpp"
#include "workspace/sidebar_layout.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <format>
#include <tuple>
#include <utility>

namespace ed {

using namespace teamfaces;

namespace {
constexpr float kRow = 50.0f, kFace = 17.0f, kPad = 6.0f; // a row, its face's radius, the list's edges
} // namespace

TeamPanel::TeamPanel(EditorApp& app, Team& team, std::function<void(const std::string&)> edit) : app_(app), team_(team), edit_(std::move(edit)) {
	app_.commands().add("explorer.section.team", "Explorer: Toggle Team & Bots Section", "", [this] {
		app_.explorer().set_section_collapsed(sidebar::kTeam, !app_.explorer().section_collapsed(sidebar::kTeam));
		refresh();
	});
	font_ = Rfont_get_default();
	bold_ = Rfont_get_variant(font_, R_FONT_BOLD);
	canvas_ = Rwidget_create(R_WIDGET_CUSTOM);
	Rcustom_set_paint_callback(canvas_, &TeamPanel::paint, this);
	Rwidget_set_event_callback(canvas_, &TeamPanel::event, this);
	const std::string buttons = std::format(R"x(<HBox Spacing="0">
			<Button Style="Flat" OnClicked="team.map" Tooltip="The map of the whole team: who is at work, who called whom"><Image Source="{}" TintText="true" Width="12" Height="12"/></Button>
			<Button Name="team.teams.button" Style="Flat" OnClicked="team.teams" AccessibleName="Teams" Tooltip="Teams: pick the team at work (only its bots and skills load), make one, choose its bots"><Image Source="{}" TintText="true" Width="12" Height="12"/></Button>
			<Button Style="Flat" OnClicked="team.new" AccessibleName="New bot" Tooltip="New Bot...">+</Button>
		</HBox>)x", files::generic(app_.ui_dir() / "icons" / "grid.svg"), files::generic(app_.ui_dir() / "icons" / "bots.svg"));
	header_ = Rwidget_create_from_xml(buttons.c_str(), buttons.size());
	app_.explorer().add_section(sidebar::kTeam, team::squad_title(team_.squad()), canvas_, "explorer.section.team", header_);
	app_.commands().add("team.teams", "Team: Switch Team...", "", [this] { open_teams_menu(); });
	app_.commands().add("team.teams.new", "Team: New Team...", "", [this] { new_team(); });
	app_.commands().add("team.teams.bots", "Team: Choose the Bots of the Team...", "", [this] {
		if (const team::Squad* s = team_.squad()) edit_team(s->id);
		else new_team();
	});
	listener_ = app_.activity().model().subscribe([this, alive = alive_] {
		if (*alive) refresh();
	});
	refresh();
}

TeamPanel::~TeamPanel() {
	*alive_ = false;
	if (menu_ != R_INVALID_ID && Ris_initialized() && Rwidget_is_valid(menu_)) Rwidget_destroy(menu_);
}

void TeamPanel::refresh() {
	app_.explorer().set_section_title(sidebar::kTeam, team::squad_title(team_.squad())); // folded too: its header shows it
	const Explorer& explorer = app_.explorer();
	if (!explorer.panel_shown(sidebar::kTeam) || explorer.section_collapsed(sidebar::kTeam)) return;
	faces_ = read(app_, team_, demo_);
	std::erase_if(faces_, [this](const Face& f) { return !f.enabled && f.id != team_.maestro().id; });
	app_.explorer().set_section_count(sidebar::kTeam, std::to_string(faces_.size() - 1));
	Rwidget_invalidate(canvas_);
}

// ---- teams of bots (team/squads, docs/plans/bot-teams.md) ----

void TeamPanel::open_teams_menu() {
	std::vector<std::tuple<std::string, bool, std::function<void()>>> items; // label ("" a separator), checked, action
	const team::Squads& all = team_.squads();
	items.emplace_back("All bots (no team)", all.current() == nullptr, [this] { select_team(""); });
	for (const team::Squad& s : all.list) {
		const std::string id = s.id;
		items.emplace_back(std::format("{}  \xC2\xB7 {} bot{}", s.name, s.bots.size(), s.bots.size() == 1 ? "" : "s"), all.active == s.id, [this, id] { select_team(id); });
	}
	items.emplace_back("", false, nullptr);
	items.emplace_back("New Team...", false, [this] { new_team(); });
	if (const team::Squad* s = all.current()) {
		const std::string id = s->id, name = s->name;
		items.emplace_back(std::format("Bots and Skills of {}...", name), false, [this, id] { edit_team(id); });
		items.emplace_back(std::format("Rename {}...", name), false, [this, id] { rename_team(id); });
		items.emplace_back(std::format("Delete {}...", name), false, [this, id] { delete_team(id); });
	}
	if (menu_ != R_INVALID_ID && Rwidget_is_valid(menu_)) Rwidget_destroy(menu_);
	menu_ = Rwidget_create(R_WIDGET_MENU);
	menu_actions_.clear();
	for (auto& [label, checked, fn] : items) {
		if (label.empty()) {
			Rmenu_add_separator(menu_);
			continue;
		}
		const Rid item = Rmenu_add_item(menu_, label.c_str());
		if (checked) {
			Rmenu_item_set_checkable(item, R_TRUE);
			Rmenu_item_set_checked(item, R_TRUE);
		}
		menu_actions_.push_back(std::move(fn));
		Rwidget_set_user_handle(item, reinterpret_cast<void*>(static_cast<uintptr_t>(menu_actions_.size())));
		Rmenu_item_set_clicked_callback(item, &TeamPanel::on_menu_item, this);
	}
	float x = 0, y = 0, width = 0, height = 0;
	const Rid anchor = header_ != R_INVALID_ID ? Rwidget_find(header_, "team.teams.button") : R_INVALID_ID;
	if (anchor != R_INVALID_ID) Rwidget_get_rect(anchor, &x, &y, &width, &height);
	Rmenu_open(menu_, app_.window(), x, y + height + 4.0f);
}

void TeamPanel::on_menu_item(Rid item, void* user_data) {
	auto* self = static_cast<TeamPanel*>(user_data);
	const size_t i = static_cast<size_t>(reinterpret_cast<uintptr_t>(Rwidget_get_user_handle(item)));
	if (i == 0 || i > self->menu_actions_.size()) return;
	std::function<void()> fn = self->menu_actions_[i - 1];
	post_ui([fn, alive = self->alive_] {
		if (*alive && fn) fn();
	});
}

bool TeamPanel::save_teams(team::Squads squads) {
	std::string error;
	if (!team_.set_squads(std::move(squads), error)) {
		app_.status("Teams not saved: {}", error);
		return false;
	}
	refresh();
	return true;
}

void TeamPanel::select_team(const std::string& id) {
	team::Squads squads = team_.squads();
	if (squads.active == id || !squads.select(id)) return;
	if (save_teams(std::move(squads))) {
		const team::Squad* s = team_.squad();
		if (s) app_.status("Team {} at work: only its bots and skills load in the sessions started from now on.", s->name);
		else app_.status("All bots at work (no team selected).");
	}
}

void TeamPanel::new_team() {
	const auto name = prompt_text(app_.window(), "New Team", "Its name (Impl, Marketing...). A team answers to one kind of work: only its bots load while it is selected.", "");
	if (!name || name->find_first_not_of(" \t") == std::string::npos) return;
	team::Squads squads = team_.squads();
	const std::string id = squads.add(*name).id;
	const auto picked = team::edit_squad(app_.window(), *squads.find(id), team_bots(), team_skills());
	if (!picked) return; // cancelled: no team made
	*squads.find(id) = *picked;
	squads.select(id);
	save_teams(std::move(squads));
}

void TeamPanel::edit_team(const std::string& id) {
	team::Squads squads = team_.squads();
	team::Squad* s = squads.find(id);
	if (!s) return;
	const auto picked = team::edit_squad(app_.window(), *s, team_bots(), team_skills());
	if (!picked) return;
	*s = *picked;
	save_teams(std::move(squads));
}

void TeamPanel::rename_team(const std::string& id) {
	team::Squads squads = team_.squads();
	const team::Squad* s = squads.find(id);
	if (!s) return;
	const auto name = prompt_text(app_.window(), "Rename Team", "Its new name", s->name);
	if (name && squads.rename(id, *name)) save_teams(std::move(squads));
}

void TeamPanel::delete_team(const std::string& id) {
	team::Squads squads = team_.squads();
	const team::Squad* s = squads.find(id);
	if (!s) return;
	if (!confirm(app_.window(), "Delete Team", std::format("Delete the team {}? Its bots stay, and every bot works again.", s->name))) return;
	squads.remove(id);
	save_teams(std::move(squads));
}

std::vector<team::Teammate> TeamPanel::team_bots() const {
	// the bots the user has on (a bot they turned off stays off in any team)
	std::vector<team::Teammate> out;
	for (const team::Teammate& t : team_.members())
		if (t.enabled || team_.benched(t.id)) out.push_back(t);
	return out;
}

std::vector<team::Skill> TeamPanel::team_skills() const {
	std::vector<team::Skill> out = team_.skills();
	for (const team::EngineSkills& e : team_.engine_skills())
		for (const team::Skill& s : e.skills)
			if (std::none_of(out.begin(), out.end(), [&](const team::Skill& o) { return o.name == s.name; })) out.push_back(s);
	std::sort(out.begin(), out.end(), [](const team::Skill& a, const team::Skill& b) { return a.name < b.name; });
	return out;
}

void TeamPanel::fit_height(float needed) {
	const Rid pane = Rwidget_get_parent(canvas_), splitter = pane != R_INVALID_ID ? Rwidget_get_parent(pane) : R_INVALID_ID;
	if (splitter == R_INVALID_ID) return;
	const auto height = [](Rid w) {
		float x = 0, y = 0, width = 0, h = 0;
		Rwidget_get_rect(w, &x, &y, &width, &h);
		return h;
	};
	const float now = height(pane), header = now - height(canvas_);
	if (fitted_ > 0.0f && std::abs(now - fitted_) > 3.0f) return; // dragged since: the user's
	std::vector<std::pair<Rid, float>> others;
	float rest = 0;
	for (int i = 0; i < Rwidget_get_child_count(splitter); ++i) {
		const Rid child = Rwidget_get_child(splitter, i);
		if (child == pane || Rwidget_get_visibility(child) != R_VISIBLE) continue;
		others.emplace_back(child, height(child));
		rest += others.back().second;
	}
	if (others.empty() || rest < 1.0f || now < 1.0f) return;
	const float total = now + rest, want = std::min(needed + header, total * 0.5f);
	fitted_ = want;
	if (std::abs(want - now) < 1.0f) return;
	// (a splitter's weights are heights)
	Rslot_set_fill(pane, want);
	for (const auto& [child, h] : others) Rslot_set_fill(child, h * (total - want) / rest);
}

int TeamPanel::at(float x, float y) const {
	for (size_t i = 0; i < faces_.size(); ++i) {
		const Face& f = faces_[i];
		if (x >= f.x && y >= f.y && x < f.x + f.w && y < f.y + f.h) return static_cast<int>(i);
	}
	return -1;
}

void TeamPanel::paint(Rid, RPainter* p, float width, float height, void* user_data) {
	auto* self = static_cast<TeamPanel*>(user_data);
	if (self->faces_.empty() || width < 1.0f || height < 1.0f) return;
	const bool dark = Rtheme_is_dark() != 0;
	const Rgb ink = theme(R_COLOR_TEXT);
	const float needed = static_cast<float>(self->faces_.size()) * kRow + kPad * 2.0f;
	self->over_ = std::max(0.0f, needed - height);
	self->scroll_ = std::clamp(self->scroll_, 0.0f, self->over_);
	if (needed != self->needed_) { // the first time, a bot more
		self->needed_ = needed;
		post_ui([self, alive = self->alive_] {
			if (*alive) self->fit_height(self->needed_);
		});
	}
	Rdraw_push_clip_rect(p, 0, 0, width, height);
	const int64_t now = std::time(nullptr);
	for (size_t i = 0; i < self->faces_.size(); ++i) {
		Face& f = self->faces_[i];
		f.x = kPad;
		f.y = kPad + static_cast<float>(i) * kRow - self->scroll_;
		f.w = width - kPad * 2.0f;
		f.h = kRow;
		if (f.y > height || f.y + f.h < 0) continue;
		if (self->hovered_ == f.id) {
			const Rgb hover = theme(R_COLOR_ROW_HOVERED);
			Rdraw_rect(p, f.x, f.y + 1.0f, f.w, f.h - 2.0f, 8.0f, hover.r, hover.g, hover.b, theme_alpha(R_COLOR_ROW_HOVERED));
		}
		teamfaces::draw(p, f, f.x + 8.0f + kFace, f.y + f.h * 0.5f, kFace, 0.7f, self->bold_, false);
		const float left = f.x + 8.0f + kFace * 2.0f + 11.0f, right = f.x + f.w - 9.0f;
		const float top = f.y + 8.0f, below = f.y + 26.0f;
		const bool on = lit(f.state);
		const Rgb st = state_color(f.state, dark);
		// at work: its state's word; else when it was last heard of
		const std::string aside = on ? std::string(state_words(f.state)) : when_text(f.when, now);
		const float aside_w = aside.empty() ? 0.0f : text_width(self->font_, 10.5f, aside);
		if (aside_w > 0.0f) {
			const Rgb c = on ? (dark ? st : mix(st, { 0, 0, 0 }, 0.3f)) : ink;
			Rdraw_text(p, self->font_, 10.5f, right - aside_w, top + 1.5f, aside.c_str(), c.r, c.g, c.b, on ? 1.0f : 0.5f);
		}
		const std::string name = fit(self->bold_, 12.5f, f.name, right - left - aside_w - (aside_w > 0.0f ? 8.0f : 0.0f));
		Rdraw_text(p, self->bold_, 12.5f, left, top, name.c_str(), ink.r, ink.g, ink.b, 0.95f);
		float end = right;
		if (f.unread && !on) {
			const Rgb blue = state_color(activity::State::DoneUnread, dark);
			Rdraw_circle(p, right - 3.5f, below + 7.0f, 3.5f, blue.r, blue.g, blue.b, 1.0f);
			end -= 14.0f;
		}
		const std::string line = fit(self->font_, 11.5f, !f.last.empty() ? f.last : !f.role.empty() ? f.role : f.engine, end - left);
		Rdraw_text(p, self->font_, 11.5f, left, below, line.c_str(), ink.r, ink.g, ink.b, 0.55f);
	}
	Rdraw_pop_clip_rect(p);
}

int TeamPanel::event(Rid widget, const REvent* event, void* user_data) {
	auto* self = static_cast<TeamPanel*>(user_data);
	const int i = event->type == R_EVENT_MOUSE_LEAVE ? -1 : self->at(event->local_x, event->local_y);
	const Face* f = i < 0 ? nullptr : &self->faces_[static_cast<size_t>(i)];
	switch (event->type) {
	case R_EVENT_MOUSE_MOVE:
	case R_EVENT_MOUSE_LEAVE: {
		const std::string hot = f ? f->id : std::string();
		if (hot != self->hovered_) {
			self->hovered_ = hot;
			Rwidget_invalidate(widget);
		}
		std::string tip;
		if (f) {
			tip = f->name + (f->role.empty() ? "" : " \xC2\xB7 " + f->role) + " \xC2\xB7 " + f->engine;
			if (lit(f->state)) tip += std::format("\n{}{}{}", state_words(f->state), f->doing.empty() ? "" : ": ", f->doing);
			tip += "\nClick: its specification";
		}
		Rwidget_set_tooltip(widget, tip.c_str());
		Rwidget_set_cursor(widget, f ? R_CURSOR_HAND : R_CURSOR_ARROW);
		return R_FALSE;
	}
	case R_EVENT_MOUSE_DOWN:
		if (event->button != R_MOUSE_LEFT) return R_FALSE;
		self->pressed_ = f ? f->id : std::string();
		return f ? R_TRUE : R_FALSE;
	case R_EVENT_MOUSE_UP: {
		if (event->button != R_MOUSE_LEFT) return R_FALSE;
		const std::string pressed = std::exchange(self->pressed_, std::string());
		if (!f || pressed != f->id) return R_FALSE;
		post_ui([self, alive = self->alive_, pressed] {
			if (*alive) self->edit_(pressed);
		});
		return R_TRUE;
	}
	case R_EVENT_MOUSE_WHEEL:
		if (self->over_ <= 0.0f) return R_FALSE;
		self->scroll_ = std::clamp(self->scroll_ - event->wheel_y * (event->wheel_precise ? 24.0f : 48.0f), 0.0f, self->over_);
		Rwidget_invalidate(widget);
		return R_TRUE;
	default: return R_FALSE;
	}
}

void TeamPanel::test(const std::string& command) {
	float x = 0, y = 0, w = 0, h = 0;
	Rwidget_get_rect(canvas_, &x, &y, &w, &h);
	if (command == "demo") {
		demo_ = true;
		refresh();
	} else if (command.starts_with("hover:")) {
		for (const Face& f : faces_)
			if (f.id == command.substr(6)) Rwindow_inject_mouse_move(app_.window(), x + f.x + f.w * 0.5f, y + f.y + f.h * 0.4f);
	} else if (command == "dump") {
		std::fprintf(stderr, "[teampanel] shown=%d bots=%zu rect=%.0f,%.0f,%.0f,%.0f over=%.0f\n",
			app_.explorer().panel_shown(sidebar::kTeam) && !app_.explorer().section_collapsed(sidebar::kTeam) ? 1 : 0, faces_.empty() ? size_t{ 0 } : faces_.size() - 1, x, y, w, h, over_);
		for (const Face& f : faces_)
			std::fprintf(stderr, "[teampanel] %s state=%s caller=%s box=%.0f,%.0f,%.0f,%.0f\n", f.id.c_str(), activity::state_key(f.state), f.caller.empty() ? "-" : f.caller.c_str(), f.x, f.y, f.w, f.h);
	}
}

} // namespace ed
