#include "nav/switcher.hpp"

#include "activity/activity_hub.hpp"
#include "app/editor_app.hpp"
#include "core/command_registry.hpp"
#include "core/files.hpp"
#include "core/modal_panel.hpp"
#include "core/rich_list.hpp"
#include "nav/places.hpp"
#include "session/session_model.hpp"
#include "session/sessions.hpp"
#include "team/team.hpp"
#include "workspace/workspace_list.hpp"
#include "workspace/workspaces_panel.hpp"

#include <algorithm>
#include <filesystem>
#include <string_view>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <set>

namespace ed {

namespace fs = std::filesystem;

using activity::State;

namespace {

RichList::Seg seg(std::string text, RichList::Tone tone = RichList::Tone::Text) {
	RichList::Seg s;
	s.text = std::move(text);
	s.tone = tone;
	return s;
}

const char* glyph(State s) {
	switch (s) {
	case State::NeedsYou: return "\xE2\x97\x86";   // ◆
	case State::Error: return "\xE2\x9C\x95";      // ✕
	case State::Stuck: return "!";
	case State::Working: return "\xE2\x97\x8F";    // ●
	case State::Queued: return "\xE2\x98\xB0";     // ☰
	case State::DoneUnread: return "\xE2\x9C\x93"; // ✓
	case State::Idle: return "\xE2\x97\x8B";       // ○
	}
	return "";
}

RichList::Tone tone_of(State s) {
	switch (s) {
	case State::NeedsYou: return RichList::Tone::Warning;
	case State::Error:
	case State::Stuck: return RichList::Tone::Danger;
	case State::Working: return RichList::Tone::Success;
	case State::Queued: return RichList::Tone::Dim;
	case State::DoneUnread: return RichList::Tone::Info;
	case State::Idle: return RichList::Tone::Faint;
	}
	return RichList::Tone::Text;
}

std::string input_text(Rid input) {
	const char* raw = input != R_INVALID_ID ? Rtext_input_get_text(input) : nullptr;
	return raw ? std::string(raw) : std::string();
}

std::string base_name(const std::string& path) {
	if (path.empty()) return {};
	const std::string name = fs::path(path).filename().string();
	return name.empty() ? path : name;
}

std::string ago(int64_t ms) {
	if (ms <= 0) return {};
	const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
	return activity::elapsed(std::max<int64_t>(0, (now - ms) / 1000)) + " ago";
}

} // namespace

Switcher::Switcher(EditorApp& app, Places& places) : app_(app), places_(places) {}

Switcher::~Switcher() {
	*alive_ = false;
	if (root_ != R_INVALID_ID && Ris_initialized() && Rwidget_is_valid(root_)) Rwidget_set_event_callback(root_, nullptr, nullptr);
}

bool Switcher::build() {
	if (modal_) return root_ != R_INVALID_ID;
	const Rid find = app_.widget("findwidget");
	const Rid overlay = find != R_INVALID_ID ? Rwidget_get_parent(find) : R_INVALID_ID;
	if (overlay == R_INVALID_ID) return false;
	modal_ = std::make_unique<ModalPanel>(overlay, files::generic(app_.ui_dir()), "Switch To", "command", "switcher.content");
	modal_->set_size_policy("switcher", 0.44f, 0.52f);
	root_ = Rwidget_create_from_xml_file(files::generic(app_.ui_dir() / "panels" / "switcher.xml").c_str());
	if (root_ == R_INVALID_ID) return false;
	Rwidget_add_child(modal_->content(), root_);
	Rslot_set_fill(root_, 1.0f);
	filter_ = find_widget(root_, "switcher.filter");
	hint_ = find_widget(root_, "switcher.hint");
	// Ctrl's release (it bubbles up from the list / the filter): quick navigation goes
	Rwidget_set_event_callback(root_, &Switcher::on_root_event, this);

	list_ = std::make_unique<RichList>();
	list_->set_empty_text("No session or workspace matches.");
	if (const Rid box = find_widget(root_, "switcher.list"); box != R_INVALID_ID) {
		Rwidget_add_child(box, list_->widget());
		Rslot_set_fill(list_->widget(), 1.0f);
	}
	list_->on_activate = [this](int) { go(); };
	list_->on_click = [this](int) { quick_ = false; }; // the mouse picked: Ctrl's release does nothing now
	list_->on_key = [this](const REvent& e) { return on_key(e); };

	if (filter_ != R_INVALID_ID) {
		Rtext_input_set_changed_callback(filter_, [](Rid, const char*, void* user_data) {
			auto* self = static_cast<Switcher*>(user_data);
			if (self->filling_) return;
			self->quick_ = false; // typing: Enter goes, not Ctrl's release
			self->fill();
		}, this);
		Rwidget_set_event_callback(filter_, [](Rid, const REvent* event, void* user_data) -> int {
			auto* self = static_cast<Switcher*>(user_data);
			if (event->type == R_EVENT_TEXT && self->swallow_ != 0) {
				const bool same = event->codepoint == static_cast<Ruint>(self->swallow_);
				self->swallow_ = 0;
				if (same) return R_TRUE;
			}
			if (event->type != R_EVENT_KEY_DOWN || !self->list_) return R_FALSE;
			self->swallow_ = 0;
			if (event->key == R_KEY_DOWN || event->key == R_KEY_UP) {
				self->step(event->key == R_KEY_DOWN ? 1 : -1);
				return R_TRUE;
			}
			if (event->key == R_KEY_ENTER || event->key == R_KEY_KP_ENTER) {
				self->go();
				return R_TRUE;
			}
			return R_FALSE;
		}, this);
	}
	modal_->on_open = [this] {
		if (list_) list_->focus();
	};
	modal_->on_close = [this] { quick_ = false; };
	return true;
}

void Switcher::open(bool quick) {
	if (!build()) return;
	quick_ = quick;
	filling_ = true;
	if (filter_ != R_INVALID_ID) Rtext_input_set_text(filter_, "");
	filling_ = false;
	const std::string again = CommandRegistry::display(app_.commands().find("places.switcher") ? app_.commands().find("places.switcher")->keys : std::string("Ctrl+R"));
	set_text(hint_, std::format("{} again: next \xC2\xB7 release: go \xC2\xB7 \xE2\x86\x91\xE2\x86\x93 move \xC2\xB7 Enter go \xC2\xB7 type to filter \xC2\xB7 Esc close", again.empty() ? "\xE2\x8C\x83R" : again));
	collect();
	modal_->open();
	fill();
	list_->focus();
}

void Switcher::close() {
	quick_ = false;
	if (modal_ && modal_->visible()) modal_->close();
}

bool Switcher::is_open() const { return modal_ && modal_->visible(); }

void Switcher::collect() {
	entries_.clear();
	Sessions& sessions = app_.sessions();
	const WorkspacesPanel& wsp = app_.workspaces();
	auto workspace_name = [&wsp](const std::string& id) {
		const wslist::Entry* e = wsp.ready() ? wsp.list().find(id) : nullptr;
		return e ? e->name : std::string();
	};
	auto add_session = [&](const std::string& key, const std::string& ws) {
		const session::SessionRecord* r = sessions.find_record(key);
		if (!r) return;
		Entry e;
		e.place = { ws.empty() ? sessions.workspace_of_session(key) : ws, key };
		const team::Teammate& who = app_.team().who(r->agent);
		e.text = sessions.session_title(key) + "  " + workspace_name(e.place.workspace) + "  " + base_name(r->cwd) + "  " + who.name;
		entries_.push_back(std::move(e));
	};
	auto add_workspace = [&](const std::string& id) {
		const wslist::Entry* w = wsp.ready() ? wsp.list().find(id) : nullptr;
		if (!w) return;
		Entry e;
		e.place = { id, "" };
		e.text = w->name;
		for (const std::string& root : w->roots) e.text += "  " + base_name(root);
		entries_.push_back(std::move(e));
	};
	std::set<std::string> sessions_in, workspaces_in;
	// the workspace shown is not a row of its own (going there changes nothing; its sessions are rows)
	workspaces_in.insert(places_.here().workspace);
	// what was used, newest first: the place in front first
	for (const nav::MruEntry& m : places_.mru().entries()) {
		if (!places_.valid(m.place)) continue;
		if (!m.place.session.empty()) {
			if (!sessions_in.insert(m.place.session).second) continue;
			add_session(m.place.session, sessions.workspace_of_session(m.place.session));
		} else {
			if (!workspaces_in.insert(m.place.workspace).second) continue;
			add_workspace(m.place.workspace);
		}
	}
	// then every workspace not listed on its own, the open sessions not visited yet (typing finds them)
	if (wsp.ready()) {
		for (const wslist::Entry& w : wsp.list().items) {
			if (workspaces_in.insert(w.id).second) add_workspace(w.id);
		}
	}
	for (const activity::Item* i : app_.activity().model().sorted()) {
		if (i->kind != activity::Kind::Session || !i->open || i->session.empty()) continue;
		if (sessions_in.insert(i->session).second) add_session(i->session, i->workspace_id);
	}
}

void Switcher::fill() {
	if (!list_) return;
	Sessions& sessions = app_.sessions();
	const WorkspacesPanel& wsp = app_.workspaces();
	const std::string query = input_text(filter_);
	std::vector<std::string> texts;
	texts.reserve(entries_.size());
	for (const Entry& e : entries_) texts.push_back(e.text);
	shown_ = nav::rank(texts, query);
	const nav::Place here = places_.here();
	std::vector<RichList::Row> rows;
	for (const size_t at : shown_) {
		const Entry& e = entries_[at];
		RichList::Row r;
		r.key = e.place.session.empty() ? "ws:" + e.place.workspace : "s:" + e.place.session;
		const bool current = e.place.same(here);
		const wslist::Entry* w = wsp.ready() ? wsp.list().find(e.place.workspace) : nullptr;
		RichList::Seg space;
		space.image_lines = 2.0f;
		if (!e.place.session.empty()) {
			const session::SessionRecord* rec = sessions.find_record(e.place.session);
			const team::Teammate& who = app_.team().who(rec ? rec->agent : std::string());
			const activity::Item* item = app_.activity().item_of(e.place.session);
			const State state = item ? item->state : State::Idle;
			RichList::Seg face;
			const Rid tex = who.mascot.empty() ? R_INVALID_ID : app_.team().texture(who.mascot, who.color);
			if (tex != R_INVALID_ID) {
				face.image = tex;
				face.image_lines = 2.0f;
			} else {
				face = seg(who.name);
				face.avatar = true;
			}
			face.tip = who.name;
			r.line1.push_back(face);
			RichList::Seg mark = seg(glyph(state), tone_of(state));
			mark.tip = activity::state_key(state);
			r.line1.push_back(mark);
			RichList::Seg title = seg(sessions.session_title(e.place.session));
			title.bold = true;
			title.fill = true;
			r.line1.push_back(title);
			RichList::Seg where = seg(w ? w->name : std::string(), RichList::Tone::Dim);
			where.right = true;
			where.size = -1.0f;
			if (!where.text.empty()) r.line1.push_back(where);
			space.image_space = tex != R_INVALID_ID;
			if (!space.image_space) space.width = 1.0f;
			r.line2.push_back(space);
			std::string doing = item && !item->snippet.empty() ? item->snippet : std::string();
			if (doing.empty() && rec) doing = who.name + " \xC2\xB7 " + base_name(rec->cwd);
			RichList::Seg line = seg(doing, state == State::NeedsYou ? RichList::Tone::Warning : RichList::Tone::Dim);
			line.fill = true;
			line.size = -1.0f;
			r.line2.push_back(line);
			if (state == State::NeedsYou) {
				RichList::Seg needs = seg("needs you", RichList::Tone::Warning);
				needs.chip = true;
				needs.right = true;
				needs.size = -1.0f;
				r.line2.push_back(needs);
			}
		} else {
			RichList::Seg face = seg(w ? w->name : e.place.workspace);
			face.avatar = true;
			r.line1.push_back(face);
			RichList::Seg title = seg(w ? w->name : e.place.workspace);
			title.bold = true;
			title.fill = true;
			r.line1.push_back(title);
			RichList::Seg kind = seg("Workspace", RichList::Tone::Dim);
			kind.right = true;
			kind.size = -1.0f;
			r.line1.push_back(kind);
			space.width = 1.0f;
			r.line2.push_back(space);
			std::string roots;
			if (w) {
				for (const std::string& root : w->roots) roots += (roots.empty() ? "" : " \xC2\xB7 ") + base_name(root);
			}
			RichList::Seg line = seg(roots.empty() ? std::string("no folder") : roots, RichList::Tone::Dim);
			line.fill = true;
			line.size = -1.0f;
			r.line2.push_back(line);
			const activity::Counts c = app_.activity().counts(e.place.workspace);
			if (c.needs_you > 0) {
				RichList::Seg needs = seg(std::format("{} need{} you", c.needs_you, c.needs_you == 1 ? "s" : ""), RichList::Tone::Warning);
				needs.chip = true;
				needs.right = true;
				needs.size = -1.0f;
				r.line2.push_back(needs);
			} else if (c.working > 0) {
				RichList::Seg working = seg(std::format("\xE2\x97\x8F {} working", c.working), RichList::Tone::Success);
				working.right = true;
				working.size = -1.0f;
				r.line2.push_back(working);
			}
		}
		const int mru_at = places_.mru().index_of(e.place);
		RichList::Seg when = seg(current ? std::string("here") : mru_at >= 0 ? ago(places_.mru().entries()[static_cast<size_t>(mru_at)].used_ms) : std::string(), RichList::Tone::Faint);
		when.right = true;
		when.size = -1.0f;
		if (!when.text.empty()) r.line2.push_back(when);
		rows.push_back(std::move(r));
	}
	list_->set_rows(std::move(rows));
	// the place before this one (the first row is where the user is), else the best match
	int select = 0;
	if (query.empty() && shown_.size() > 1 && entries_[shown_[0]].place.same(here)) select = 1;
	if (!shown_.empty()) list_->select(select, false);
}

void Switcher::step(int delta) {
	if (!list_ || shown_.empty()) return;
	const int n = static_cast<int>(shown_.size());
	const int at = list_->selected() < 0 ? 0 : list_->selected();
	list_->select(((at + delta) % n + n) % n, true);
}

void Switcher::go() {
	if (!list_) return;
	const int at = list_->selected();
	if (at < 0 || static_cast<size_t>(at) >= shown_.size()) return;
	const nav::Place place = entries_[shown_[static_cast<size_t>(at)]].place;
	close();
	std::weak_ptr<bool> alive = alive_;
	post_ui([this, alive, place] {
		const auto a = alive.lock();
		if (!a || !*a) return;
		nav::Stop stop;
		stop.place = place;
		if (!places_.go(stop, false)) app_.status("That session or workspace is gone.");
	});
}

bool Switcher::on_key(const REvent& e) {
	// R again with Ctrl held: the next row (Shift: the one before)
	if (e.key == R_KEY_R && (e.modifiers & R_MOD_CTRL) && !(e.modifiers & (R_MOD_ALT | R_MOD_SUPER))) {
		step((e.modifiers & R_MOD_SHIFT) ? -1 : 1);
		return true;
	}
	if (e.modifiers & (R_MOD_CTRL | R_MOD_SUPER | R_MOD_ALT)) return false;
	// a letter / digit: the filter takes it
	char c = 0;
	if (e.key >= R_KEY_A && e.key <= R_KEY_Z) c = static_cast<char>((e.modifiers & R_MOD_SHIFT ? 'A' : 'a') + (e.key - R_KEY_A));
	else if (e.key >= R_KEY_0 && e.key <= R_KEY_9) c = static_cast<char>('0' + (e.key - R_KEY_0));
	else if (e.key == R_KEY_SPACE) c = ' ';
	if (!c || filter_ == R_INVALID_ID) return false;
	std::string text = input_text(filter_) + c;
	swallow_ = c;
	Rtext_input_set_text(filter_, text.c_str());
	Rwidget_focus(filter_);
	return true;
}

bool Switcher::quick_release(const REvent& e) {
	if (!quick_ || e.type != R_EVENT_KEY_UP) return false;
	if (e.key != R_KEY_LEFT_CTRL && e.key != R_KEY_RIGHT_CTRL) return false;
	go();
	return true;
}

int Switcher::on_root_event(Rid, const REvent* event, void* user_data) {
	auto* self = static_cast<Switcher*>(user_data);
	if (event->type == R_EVENT_KEY_DOWN && event->key == R_KEY_R && (event->modifiers & R_MOD_CTRL)) {
		self->step((event->modifiers & R_MOD_SHIFT) ? -1 : 1);
		return R_TRUE;
	}
	if (event->type != R_EVENT_KEY_UP || !self->quick_) return R_FALSE;
	const bool ctrl_key = event->key == R_KEY_LEFT_CTRL || event->key == R_KEY_RIGHT_CTRL;
	if (ctrl_key || !(event->modifiers & R_MOD_CTRL)) {
		self->go();
		return R_TRUE;
	}
	return R_FALSE;
}

void Switcher::test(const std::string& what) {
	if (what == "rows") {
		std::fprintf(stderr, "places: switcher visible=%d quick=%d rows=%zu selected=%d\n", is_open() ? 1 : 0, quick_ ? 1 : 0, shown_.size(), list_ ? list_->selected() : -1);
		if (!list_) return;
		for (size_t k = 0; k < list_->rows().size(); ++k) {
			const RichList::Row& r = list_->rows()[k];
			std::string line;
			for (const RichList::Seg& s : r.line1) line += (line.empty() ? "" : " ") + s.text;
			line += " |";
			for (const RichList::Seg& s : r.line2) {
				if (!s.text.empty()) line += " " + s.text;
			}
			std::fprintf(stderr, "places: row %zu %s %s\n", k, r.key.c_str(), line.c_str());
		}
	} else if (what.starts_with("filter:")) {
		if (filter_ != R_INVALID_ID) Rtext_input_set_text(filter_, what.substr(7).c_str());
		quick_ = false;
		fill();
	} else if (what.starts_with("select:")) {
		if (list_) list_->select(std::atoi(what.c_str() + 7), true);
	} else if (what == "enter") go();
	else if (what == "step") step(1);
	else if (what == "step-back") step(-1);
	else if (what == "release") { // Ctrl let go
		REvent e{};
		e.type = R_EVENT_KEY_UP;
		e.key = R_KEY_LEFT_CTRL;
		on_root_event(root_, &e, this);
	} else if (what == "close") close();
}

} // namespace ed
