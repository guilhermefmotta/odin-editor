#include "workspace/workspace_board.hpp"

#include "activity/activity_hub.hpp"
#include "app/editor_app.hpp"
#include "core/crash.hpp"
#include "core/files.hpp"
#include "core/log.hpp"
#include "core/modal_panel.hpp"
#include "engine/engine_catalog.hpp"
#include "remote/target.hpp"
#include "session/session_model.hpp"
#include "team/team.hpp"
#include "workspace/change_ledger.hpp"
#include "workspace/workspace_board_view.hpp"
#include "workspace/workspace_list.hpp"
#include "workspace/workspaces_panel.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <set>
#include <thread>

namespace ed {

namespace {

int64_t now_ms() {
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

int64_t now_seconds() { return now_ms() / 1000; }

std::string input_text(Rid input) {
	const char* raw = input != R_INVALID_ID ? Rtext_input_get_text(input) : nullptr;
	return raw ? std::string(raw) : std::string();
}

bool local_root(const std::string& r) { return !r.empty() && !remote::is_uri(r) && fs::path(r).is_absolute(); }

std::string base_name(const std::string& path) {
	std::string p = path;
	while (p.size() > 1 && p.back() == '/') p.pop_back();
	const size_t slash = p.find_last_of('/');
	return slash == std::string::npos || slash + 1 == p.size() ? p : p.substr(slash + 1);
}

bool hex_rgb(std::string_view hex, uint32_t& out) {
	if (!hex.empty() && hex.front() == '#') hex.remove_prefix(1);
	if (hex.size() != 6) return false;
	uint32_t v = 0;
	for (char c : hex) {
		v <<= 4;
		if (c >= '0' && c <= '9') v |= static_cast<uint32_t>(c - '0');
		else if (c >= 'a' && c <= 'f') v |= static_cast<uint32_t>(c - 'a' + 10);
		else if (c >= 'A' && c <= 'F') v |= static_cast<uint32_t>(c - 'A' + 10);
		else return false;
	}
	out = v;
	return true;
}

// "Codex" for a session on another engine than Claude Code ("" Claude Code: most of them)
std::string engine_tag(const std::string& id) {
	if (id.empty() || id == "claude") return {};
	static const std::vector<engine::EngineProfile> profiles = engine::builtin_profiles();
	if (const engine::EngineProfile* p = engine::find_profile(profiles, id)) return engine::short_name(*p);
	return id;
}

int tone_of(wsboard::Stage s) {
	switch (s) {
	case wsboard::Stage::InProgress: return 1;
	case wsboard::Stage::InReview: return 2;
	case wsboard::Stage::Done: return 3;
	default: return 0;
	}
}

struct Space {
	std::string id;
	std::vector<std::string> roots;
};

// a workspace's branch, its sessions' records, its ledger's counts (a worker: small files, git's HEAD)
std::map<std::string, WorkspaceBoard::Facts> read_all(const std::vector<Space>& spaces, const fs::path& config) {
	std::map<std::string, WorkspaceBoard::Facts> out;
	const std::vector<session::SessionRecord> records = session::load_records(config / "claude" / "sessions.tsv");
	for (const Space& s : spaces) {
		WorkspaceBoard::Facts f;
		std::vector<std::string> locals;
		for (const std::string& r : s.roots)
			if (local_root(r)) locals.push_back(r);
		std::error_code ec;
		for (const std::string& r : locals)
			if (!fs::exists(fs::path(r), ec)) f.missing = true;
		if (!locals.empty() && !f.missing) f.branch = session::head_branch(fs::path(locals.front()));
		for (const session::SessionRecord& rec : records)
			if (rec.workspace == s.id) ++f.sessions;
		std::string text;
		if (files::read(config / "workspace-changes" / (s.id + ".json"), text))
			if (const auto l = wsledger::parse(text)) {
				f.changes = static_cast<int>(l->files.size());
				for (const wsledger::Entry& e : l->files)
					if (e.viewed.empty()) ++f.unreviewed;
			}
		out[s.id] = std::move(f);
	}
	return out;
}

} // namespace

WorkspaceBoard::WorkspaceBoard(EditorApp& app) : Module(app) {}

WorkspaceBoard::~WorkspaceBoard() { *alive_ = false; }

void WorkspaceBoard::init() {
	app_.commands().add("workspace.board", "Workspaces: Board\xE2\x80\xA6 (every workspace as a card: Todo, In progress, In review, Done)",
		"Mod+Alt+Shift+K", [this] { show(); });
	// a column the user chose goes when a bot starts in that workspace, even while the board is closed
	listener_ = app_.activity().model().subscribe([this, alive = alive_] {
		if (!*alive) return;
		std::vector<std::string> stale;
		const auto counts = app_.activity().model().counts_by_workspace();
		for (const wslist::Entry& e : app_.workspaces().list().items) {
			if (e.stage.empty()) continue;
			const auto c = counts.find(e.id);
			if (c == counts.end()) continue;
			const bool busy = c->second.working + c->second.queued + c->second.needs_you + c->second.stuck > 0;
			const auto chosen = wsboard::stage_from_key(e.stage);
			const auto from = wsboard::stage_from_key(e.stage_from);
			if (busy && chosen && wsboard::supersedes(wsboard::Stage::InProgress, from, *chosen)) stale.push_back(e.id);
		}
		if (!stale.empty()) clear_stale(stale);
		if (modal_ && modal_->visible()) {
			rebuild();
			fill();
		}
	});
}

void WorkspaceBoard::shutdown() {
	*alive_ = false;
	tick_.cancel();
	if (listener_ >= 0) app_.activity().model().unsubscribe(listener_);
	listener_ = -1;
}

bool WorkspaceBoard::is_open() const { return modal_ && modal_->visible(); }

bool WorkspaceBoard::build() {
	if (modal_) return root_ != R_INVALID_ID;
	const Rid find = app_.widget("findwidget");
	const Rid overlay = find != R_INVALID_ID ? Rwidget_get_parent(find) : R_INVALID_ID;
	if (overlay == R_INVALID_ID) return false;
	modal_ = std::make_unique<ModalPanel>(overlay, files::generic(app_.ui_dir()), "Workspace Board", "folder", "wsboard.content");
	modal_->set_size_policy("workspace-board", 0.86f, 0.86f);
	root_ = Rwidget_create_from_xml_file(files::generic(app_.ui_dir() / "panels" / "workspace_board.xml").c_str());
	if (root_ == R_INVALID_ID) return false;
	Rwidget_add_child(modal_->content(), root_);
	Rslot_set_fill(root_, 1.0f);
	filter_ = find_widget(root_, "wsboard.filter");
	older_ = find_widget(root_, "wsboard.older");
	table_ = find_widget(root_, "wsboard.table");
	count_ = find_widget(root_, "wsboard.count");
	view_ = std::make_unique<WorkspaceBoardView>();
	if (const Rid box = find_widget(root_, "wsboard.canvas"); box != R_INVALID_ID) {
		Rwidget_add_child(box, view_->widget());
		Rslot_set_fill(view_->widget(), 1.0f);
	}
	view_->on_open = [this](const std::string& id) { post_ui([this, id] { open_card(id); }); };
	view_->on_bot = [this](const std::string& item) { post_ui([this, item] { open_bot(item); }); };
	view_->on_drop = [this](const std::string& id, int column) { post_ui([this, id, column] { drop(id, column); }); };
	view_->on_menu = [this](const std::string& id, float x, float y) { post_ui([this, id, x, y] { menu(id, x, y); }); };

	auto on_button = [](Rid button, void* user_data) {
		auto* self = static_cast<WorkspaceBoard*>(user_data);
		post_ui([self, button] {
			if (button == self->older_) {
				self->show_older_ = !self->show_older_;
				self->rebuild();
				self->fill();
			} else if (button == self->table_) {
				self->modal_->close();
				self->app_.commands().run("workspace.manage");
			}
		});
	};
	for (Rid b : { older_, table_ })
		if (b != R_INVALID_ID) Rbutton_set_clicked_callback(b, on_button, this);
	if (filter_ != R_INVALID_ID)
		Rtext_input_set_changed_callback(filter_, [](Rid, const char*, void* user_data) {
			auto* self = static_cast<WorkspaceBoard*>(user_data);
			if (self->filling_) return;
			self->rebuild();
			self->fill();
		}, this);
	modal_->on_open = [this] {
		if (filter_ != R_INVALID_ID) Rwidget_focus(filter_);
	};
	modal_->on_close = [this] { tick_.cancel(); };
	return true;
}

void WorkspaceBoard::show() {
	if (!build()) return;
	filling_ = true;
	if (filter_ != R_INVALID_ID) Rtext_input_set_text(filter_, "");
	filling_ = false;
	show_older_ = false;
	rebuild();
	fill();
	modal_->open();
	read_facts();
	// "5 min ago", the bots' elapsed times
	tick_.start(5.0, true, [this] {
		if (!modal_ || !modal_->visible() || view_->dragging()) return;
		rebuild();
		fill();
	});
	std::fprintf(stderr, "wsboard: shown (%zu workspaces)\n", app_.workspaces().list().items.size());
}

void WorkspaceBoard::read_facts() {
	std::vector<Space> spaces;
	for (const wslist::Entry& e : app_.workspaces().list().items) spaces.push_back({ e.id, e.roots });
	const fs::path config = files::config_dir();
	auto alive = alive_;
	std::thread([this, spaces, config, alive] {
		crash::guarded("workspace board", [&] {
			auto facts = read_all(spaces, config);
			post_ui([this, alive, facts = std::move(facts)]() mutable {
				if (!*alive) return;
				facts_ = std::move(facts);
				facts_read_ = true;
				std::fprintf(stderr, "wsboard: facts read (%zu)\n", facts_.size());
				if (modal_ && modal_->visible()) {
					rebuild();
					fill();
				}
			});
		});
	}).detach();
}

void WorkspaceBoard::rebuild() {
	const wslist::List& list = app_.workspaces().list();
	const activity::Model& model = app_.activity().model();
	const auto counts = model.counts_by_workspace();
	std::vector<wsman::Row> rows;
	std::map<std::string, std::vector<activity::Item>> bots;
	for (const wslist::Entry& e : list.items) {
		wsman::Row r;
		r.id = e.id;
		r.name = e.name;
		r.roots = e.roots;
		r.used = e.used;
		r.active = e.id == list.active;
		if (const auto c = counts.find(e.id); c != counts.end()) {
			r.open = c->second.open;
			r.working = c->second.working + c->second.queued;
			r.waiting = c->second.needs_you;
			r.stuck = c->second.stuck + c->second.error;
		}
		if (const auto f = facts_.find(e.id); f != facts_.end()) {
			r.branch = f->second.branch;
			r.sessions = f->second.sessions;
			r.changes = f->second.changes;
			r.unreviewed = f->second.unreviewed;
			r.missing = f->second.missing;
		} else if (!facts_read_) {
			r.sessions = static_cast<int>(e.sessions.size()); // until the facts are read: not "no session yet"
		}
		std::vector<activity::Item>& mine = bots[e.id];
		for (const activity::Item* i : model.of_workspace(e.id)) mine.push_back(*i);
		rows.push_back(std::move(r));
	}
	board_ = wsboard::build(rows, list, bots, input_text(filter_), now_ms(), show_older_);
	// overrides the derived state moved past: cleared (only once the facts say what the state is)
	if (facts_read_ && !board_.stale.empty()) clear_stale(board_.stale);
}

void WorkspaceBoard::clear_stale(const std::vector<std::string>& ids) {
	for (const std::string& id : ids)
		if (const wslist::Entry* e = app_.workspaces().list().find(id)) {
			const bool pinned = e->pinned;
			if (app_.workspaces().set_board_state(id, "", "", pinned)) std::fprintf(stderr, "wsboard: override of %s cleared (the derived state moved on)\n", id.c_str());
		}
}

void WorkspaceBoard::fill() {
	if (!view_) return;
	const int64_t now = now_ms(), secs = now_seconds();
	auto card_of = [&](const wsboard::Card& c) {
		WorkspaceBoardView::Card v;
		v.id = c.row.id;
		v.name = c.row.name;
		std::string repo = c.row.roots.empty() ? std::string("No folder") : base_name(c.row.roots.front());
		if (c.row.roots.size() > 1) repo += std::format(" +{}", c.row.roots.size() - 1);
		v.where = c.row.branch.empty() ? repo : repo + "  \xE2\x8E\x87 " + c.row.branch; // ⎇
		v.when = c.row.active ? std::string("This window") : wsman::ago(c.row.used, now);
		v.changes = c.row.changes;
		v.unreviewed = c.row.unreviewed;
		v.by_user = c.by_user;
		v.pinned = c.pinned;
		v.active = c.row.active;
		v.missing = c.row.missing;
		v.column = std::string(wsman::stage_label(c.column));
		for (const activity::Item& i : c.bots) {
			WorkspaceBoardView::Bot b;
			b.item = i.id;
			b.name = i.bot_name.empty() ? std::string("Claude") : i.bot_name;
			b.title = i.title.empty() ? i.snippet : i.title;
			b.engine = engine_tag(i.engine);
			b.state = i.state;
			std::string detail = i.model;
			if (i.since > 0 && i.state != activity::State::Idle) detail += (detail.empty() ? "" : " \xC2\xB7 ") + activity::elapsed(std::max<int64_t>(0, secs - i.since));
			b.detail = detail;
			b.texture = i.mascot.empty() ? R_INVALID_ID : app_.team().texture(i.mascot, i.color);
			b.has_color = hex_rgb(i.color, b.color);
			v.bots.push_back(std::move(b));
		}
		return v;
	};
	std::vector<WorkspaceBoardView::Card> pinned;
	for (const wsboard::Card& c : board_.pinned) pinned.push_back(card_of(c));
	std::array<WorkspaceBoardView::Column, 4> columns;
	for (size_t i = 0; i < 4; ++i) {
		columns[i].title = std::string(wsman::stage_label(wsboard::kColumns[i]));
		columns[i].tone = tone_of(wsboard::kColumns[i]);
		for (const wsboard::Card& c : board_.columns[i]) columns[i].cards.push_back(card_of(c));
	}
	view_->set(std::move(pinned), std::move(columns));
	const size_t all = app_.workspaces().list().items.size();
	view_->set_empty_text(all == 0 ? "No workspace yet" : board_.shown() == 0 && board_.older == 0 ? "No workspace matches" : "");
	if (older_ != R_INVALID_ID) {
		set_visible(older_, board_.older > 0 || show_older_);
		Rbutton_set_text(older_, show_older_ ? "Hide Older" : std::format("Show Older ({})", board_.older).c_str());
	}
	if (count_ != R_INVALID_ID) {
		std::string text = board_.shown() == all ? std::format("{} workspace{}", all, all == 1 ? "" : "s") : std::format("{} of {} workspaces", board_.shown(), all);
		if (board_.older > 0) text += std::format(" \xC2\xB7 {} older hidden", board_.older);
		set_text(count_, text);
	}
}

// ---------------------------------------------------------------------------
//  What the user does
// ---------------------------------------------------------------------------

void WorkspaceBoard::drop(const std::string& id, int column) {
	const wsboard::Card* c = board_.find(id);
	if (!c) return;
	if (column == -1) {
		set_pinned(id, true);
		return;
	}
	if (column < 0 || column > 3) return;
	const wsboard::Stage target = wsboard::kColumns[static_cast<size_t>(column)];
	// a pinned card dragged down to a column leaves the strip
	if (c->pinned) {
		const wslist::Entry* e = app_.workspaces().list().find(id);
		if (!e) return;
		const wsboard::Choice choice = wsboard::move(c->auto_column, target);
		app_.workspaces().set_board_state(id, choice.stage, choice.from, false);
	} else {
		if (target == c->column) return;
		set_stage(id, target);
		return;
	}
	rebuild();
	fill();
}

void WorkspaceBoard::set_stage(const std::string& id, wsboard::Stage target) {
	const wsboard::Card* c = board_.find(id);
	const wslist::Entry* e = app_.workspaces().list().find(id);
	if (!c || !e) return;
	const wsboard::Choice choice = wsboard::move(c->auto_column, target);
	app_.workspaces().set_board_state(id, choice.stage, choice.from, e->pinned);
	std::fprintf(stderr, "wsboard: %s -> %s (%s)\n", e->name.c_str(), std::string(wsboard::key(target)).c_str(),
		choice.stage.empty() ? "automatic" : "set by you");
	rebuild();
	fill();
}

void WorkspaceBoard::set_pinned(const std::string& id, bool pinned) {
	const wslist::Entry* e = app_.workspaces().list().find(id);
	if (!e) return;
	app_.workspaces().set_board_state(id, e->stage, e->stage_from, pinned);
	std::fprintf(stderr, "wsboard: %s %s\n", e->name.c_str(), pinned ? "pinned" : "unpinned");
	rebuild();
	fill();
}

void WorkspaceBoard::reset(const std::string& id) {
	const wslist::Entry* e = app_.workspaces().list().find(id);
	if (!e) return;
	app_.workspaces().set_board_state(id, "", "", e->pinned);
	std::fprintf(stderr, "wsboard: %s back to automatic\n", e->name.c_str());
	rebuild();
	fill();
}

void WorkspaceBoard::open_card(const std::string& id) {
	if (!app_.workspaces().list().find(id)) return;
	if (modal_ && modal_->visible()) modal_->close();
	log::info("workspace board: open " + id);
	std::fprintf(stderr, "wsboard: open %s\n", id.c_str());
	if (id != app_.workspaces().active_id()) app_.workspaces().activate(id);
}

void WorkspaceBoard::open_bot(const std::string& item) {
	if (modal_ && modal_->visible()) modal_->close();
	std::fprintf(stderr, "wsboard: jump to %s\n", item.c_str());
	app_.activity().act(item, "open");
}

void WorkspaceBoard::menu(const std::string& id, float x, float y) {
	const wsboard::Card* c = board_.find(id);
	if (!c) return;
	menu_id_ = id;
	if (menu_ != R_INVALID_ID) Rwidget_destroy(menu_);
	menu_ = Rwidget_create(R_WIDGET_MENU);
	auto add = [this](const std::string& text, uintptr_t action, bool enabled = true) {
		const Rid item = Rmenu_add_item(menu_, text.c_str());
		Rwidget_set_user_handle(item, reinterpret_cast<void*>(action));
		if (!enabled) Rwidget_set_enabled(item, R_FALSE);
		Rmenu_item_set_clicked_callback(item, [](Rid item, void* user_data) {
			auto* self = static_cast<WorkspaceBoard*>(user_data);
			const auto action = reinterpret_cast<uintptr_t>(Rwidget_get_user_handle(item));
			const std::string ws = self->menu_id_;
			post_ui([self, action, ws] {
				switch (action) {
				case 1: self->open_card(ws); break;
				case 2: self->set_pinned(ws, true); break;
				case 3: self->set_pinned(ws, false); break;
				case 4: self->reset(ws); break;
				case 10:
				case 11:
				case 12:
				case 13: self->set_stage(ws, wsboard::kColumns[action - 10]); break;
				default: break;
				}
			});
		}, this);
	};
	add(c->row.active ? "This Window Shows It" : "Open Workspace", 1, !c->row.active);
	Rmenu_add_separator(menu_);
	add(c->pinned ? "Unpin" : "Pin to the Top", c->pinned ? 3 : 2);
	Rmenu_add_separator(menu_);
	for (size_t i = 0; i < 4; ++i) {
		const wsboard::Stage s = wsboard::kColumns[i];
		std::string label = "Move to " + std::string(wsman::stage_label(s));
		if (s == c->auto_column) label += " (automatic)";
		add(label, 10 + i, s != c->column || c->pinned);
	}
	Rmenu_add_separator(menu_);
	add(std::format("Reset to Automatic ({})", wsman::stage_label(c->auto_column)), 4, c->by_user);
	Rmenu_open(menu_, app_.window(), x, y);
}

// ---------------------------------------------------------------------------
//  Tests
// ---------------------------------------------------------------------------

std::vector<const wsboard::Card*> WorkspaceBoard::ordered() const {
	std::vector<const wsboard::Card*> out;
	for (const wsboard::Card& c : board_.pinned) out.push_back(&c);
	for (const auto& col : board_.columns)
		for (const wsboard::Card& c : col) out.push_back(&c);
	return out;
}

void WorkspaceBoard::test(const std::string& what) {
	if (what == "open" || what == "show") {
		show();
		return;
	}
	if (what == "close") {
		if (modal_) modal_->close();
		return;
	}
	if (!modal_) {
		std::fprintf(stderr, "wsboard: not open\n");
		return;
	}
	if (what == "dump") {
		rebuild(); // before the cards are listed: they point into the board
		fill();
	}
	const std::vector<const wsboard::Card*> cards = ordered();
	auto card_at = [&](const std::string& n) -> const wsboard::Card* {
		const size_t i = static_cast<size_t>(std::atoi(n.c_str()));
		return i < cards.size() ? cards[i] : nullptr;
	};
	if (what == "dump") {
		std::fprintf(stderr, "wsboard: visible=%d facts=%d shown=%zu older=%d filter=\"%s\" pinned=%zu todo=%zu progress=%zu review=%zu done=%zu\n",
			modal_->visible() ? 1 : 0, facts_read_ ? 1 : 0, board_.shown(), board_.older, input_text(filter_).c_str(), board_.pinned.size(),
			board_.columns[0].size(), board_.columns[1].size(), board_.columns[2].size(), board_.columns[3].size());
		float ox = 0, oy = 0, vw = 0, vh = 0;
		if (view_) Rwidget_get_rect(view_->widget(), &ox, &oy, &vw, &vh);
		for (size_t i = 0; i < cards.size(); ++i) {
			const wsboard::Card& c = *cards[i];
			std::string box = "-";
			if (view_)
				for (const WorkspaceBoardView::Box& b : view_->boxes())
					if (b.id == c.row.id) box = std::format("{:.0f},{:.0f},{:.0f},{:.0f}", ox + b.x, oy + b.y, b.w, b.h);
			std::fprintf(stderr, "wsboard: card %zu \"%s\" column=%s auto=%s%s%s%s%s changes=%d/%d bots=%zu%s box=%s\n", i, c.row.name.c_str(),
				c.pinned ? "pinned" : std::string(wsboard::key(c.column)).c_str(), std::string(wsboard::key(c.auto_column)).c_str(),
				c.by_user ? " set-by-you" : "", c.pinned ? (" in=" + std::string(wsboard::key(c.column))).c_str() : "", c.row.active ? " active" : "",
				c.row.missing ? " missing" : "", c.row.changes, c.row.unreviewed, c.bots.size(), view_ && view_->collapsed(c.row.id) ? " folded" : "", box.c_str());
			for (size_t k = 0; k < c.bots.size(); ++k) std::fprintf(stderr, "wsboard:   bot %zu.%zu %s\n", i, k, activity::describe(c.bots[k]).c_str());
		}
	} else if (what.starts_with("move:")) {
		const std::string arg = what.substr(5);
		const size_t colon = arg.find(':');
		const wsboard::Card* c = card_at(arg.substr(0, colon));
		const std::string where = colon == std::string::npos ? std::string() : arg.substr(colon + 1);
		if (!c) {
			std::fprintf(stderr, "wsboard: no card %s\n", arg.c_str());
			return;
		}
		const std::string id = c->row.id;
		if (where == "pinned" || where == "pin") drop(id, -1);
		else if (where == "unpin") set_pinned(id, false);
		else if (where == "auto" || where == "reset") reset(id);
		else if (const auto s = wsboard::stage_from_key(where)) drop(id, wsboard::column_index(*s));
		else std::fprintf(stderr, "wsboard: no column %s\n", where.c_str());
	} else if (what.starts_with("filter:")) {
		if (filter_ != R_INVALID_ID) Rtext_input_set_text(filter_, what.substr(7).c_str());
		rebuild();
		fill();
	} else if (what == "older") {
		show_older_ = !show_older_;
		rebuild();
		fill();
	} else if (what.starts_with("open:")) {
		if (const wsboard::Card* c = card_at(what.substr(5))) open_card(c->row.id);
	} else if (what.starts_with("bot:")) {
		const std::string arg = what.substr(4);
		const size_t colon = arg.find(':');
		const wsboard::Card* c = card_at(arg.substr(0, colon));
		const size_t k = colon == std::string::npos ? 0 : static_cast<size_t>(std::atoi(arg.c_str() + colon + 1));
		if (c && k < c->bots.size()) open_bot(c->bots[k].id);
	} else if (what.starts_with("fold:")) {
		if (const wsboard::Card* c = card_at(what.substr(5)); c && view_) view_->toggle(c->row.id);
	} else if (what.starts_with("menu:")) {
		if (const wsboard::Card* c = card_at(what.substr(5))) menu(c->row.id, 400.0f, 300.0f);
	}
}

} // namespace ed
