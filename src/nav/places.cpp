#include "nav/places.hpp"

#include "app/editor_app.hpp"
#include "core/command_registry.hpp"
#include "core/files.hpp"
#include "nav/switcher.hpp"
#include "session/agent_protocol.hpp"
#include "session/agent_view.hpp"
#include "session/chat_view.hpp"
#include "session/sessions.hpp"
#include "session/view_place.hpp"
#include "workspace/workspaces_panel.hpp"

#include <algorithm>
#include <filesystem>
#include <utility>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <string_view>
#include <system_error>

namespace ed {

namespace fs = std::filesystem;

namespace {

constexpr double kSettle = 0.25; // seconds a place stays in front before it counts

int64_t now_ms() {
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

fs::path mru_file() { return files::config_dir() / "places-mru.json"; }

std::string describe(const nav::Place& p) { return std::format("ws={} session={}", p.workspace.empty() ? "-" : p.workspace, p.session.empty() ? "-" : p.session); }

std::string describe(const session::ViewPlace& c) {
	std::string out = c.following ? std::string("follow") : std::format("top={} dy={:.0f}", c.top.index, c.dy);
	out += std::format(" cards={} turns={} groups={} sel={}", c.cards.size(), c.turns.size(), c.groups.size(), c.selection ? 1 : 0);
	if (c.selection) out += std::format(" sel={}:{}-{}:{}", c.sel_from.index, c.sel_from_offset, c.sel_to.index, c.sel_to_offset);
	return out;
}

} // namespace

Places* Places::instance_ = nullptr;

Places::Places(EditorApp& app) : Module(app) {}

Places::~Places() {
	*alive_ = false;
	if (instance_ == this) instance_ = nullptr;
}

bool Places::on_window_event(Rid window, const REvent& event) {
	Places* self = instance_;
	if (!self || !*self->alive_) return false;
	if (self->switcher_ && self->switcher_->is_open() && self->switcher_->quick_release(event)) return true;
	if (event.type != R_EVENT_KEY_DOWN) return false;
	const Ruint mods = event.modifiers & 0xFu;
	for (const char* id : { "places.back", "places.forward" }) {
		const Command* c = self->app_.commands().find(id);
		if (!c) continue;
		for (const std::string& b : c->bindings) {
			RKey key;
			Ruint m;
			if (!CommandRegistry::parse(b, key, m) || key != event.key || m != mods) continue;
			// a terminal (a custom widget that is not a chat) keeps its keys
			const Rid focus = Rwindow_get_focused_widget(window);
			if (focus != R_INVALID_ID && Rwidget_get_type(focus) == R_WIDGET_CUSTOM && !session::ChatView::focused()) return false;
			if (std::string_view(id) == "places.back") self->back();
			else self->forward();
			return true;
		}
	}
	return false;
}

void Places::init() {
	instance_ = this;
	load();
	CommandRegistry& c = app_.commands();
	// the switcher: VS Code's Open Recent keys (⌃R on macOS, Ctrl+R elsewhere); a focused terminal, vim or
	// emacs keeps its own Ctrl+R (reverse search, redo): they see keys before the window's shortcuts
	c.add("places.switcher", "Switch to a Recent Session or Workspace\xE2\x80\xA6 (hold Ctrl, press R again to step)", "Ctrl+R", [this] {
		const bool ctrl = (Rwindow_get_modifiers(app_.window()) & R_MOD_CTRL) != 0;
		if (switcher_ && switcher_->is_open()) switcher_->step(+1); // R again with the HUD up
		else open_switcher(ctrl);
	});
#ifdef __APPLE__
	const char* back_keys = "Ctrl+-";
	const char* forward_keys = "Ctrl+Shift+-";
#else
	const char* back_keys = "Alt+Left";
	const char* forward_keys = "Alt+Right";
#endif
	c.add("places.back", "Go Back (the session or workspace before)", back_keys, [this] { back(); });
	c.add("places.forward", "Go Forward (the session or workspace after)", forward_keys, [this] { forward(); });
	switcher_ = std::make_unique<Switcher>(app_, *this);
}

void Places::shutdown() {
	*alive_ = false;
	settle_timer_.cancel();
	save_timer_.cancel();
	if (mru_.dirty()) save();
	switcher_.reset();
}

nav::Place Places::here() const {
	nav::Place p;
	if (app_.workspaces().ready()) p.workspace = app_.workspaces().active_id();
	if (session::AgentView* v = app_.sessions().presence_view()) p.session = v->key();
	return p;
}

void Places::observe() {
	if (!*alive_ || !app_.workspaces().ready()) return;
	const nav::Place now = here();
	if (now == observed_) return;
	observed_ = now;
	std::weak_ptr<bool> alive = alive_;
	settle_timer_.start(kSettle, false, [this, alive] {
		if (const auto a = alive.lock(); a && *a) settle();
	});
}

void Places::settle() {
	const nav::Place now = here();
	observed_ = now;
	const bool navigated = std::exchange(navigating_, false);
	if (now == committed_) return;
	if (!navigated && !committed_.empty()) history_.left(stop_of(committed_));
	committed_ = now;
	mru_.touch(now, now_ms());
	save_soon();
}

bool Places::valid(const nav::Place& place) const {
	if (place.empty()) return false;
	if (!place.session.empty()) return app_.sessions().find_record(place.session) != nullptr;
	return app_.workspaces().ready() && app_.workspaces().list().find(place.workspace) != nullptr;
}

nav::Stop Places::stop_of(const nav::Place& place) const {
	nav::Stop s;
	s.place = place;
	if (!place.session.empty()) {
		if (session::AgentView* v = app_.sessions().session_view(place.session); v && v->valid()) s.chat = v->chat_place();
	}
	return s;
}

bool Places::go(const nav::Stop& stop, bool from_history) {
	if (!valid(stop.place)) return false;
	navigating_ = from_history;
	if (!stop.place.session.empty()) {
		app_.sessions().open_session(stop.place.session);
		if (stop.chat) {
			if (session::AgentView* v = app_.sessions().session_view(stop.place.session); v && v->valid()) v->set_chat_place(*stop.chat);
		}
	} else if (stop.place.workspace != app_.workspaces().active_id()) {
		if (!app_.workspaces().activate(stop.place.workspace)) {
			navigating_ = false;
			return false;
		}
	}
	// where it lands counts once it settled (a workspace switch may still be bringing its tabs back)
	observed_ = {};
	observe();
	return true;
}

void Places::back() {
	settle_timer_.cancel();
	if (!(here() == committed_)) settle(); // a move not settled yet is a step of its own
	const nav::Place now = here();
	// a workspace with no session in front, when it is the one shown: going there would change nothing
	const std::optional<nav::Stop> to = history_.back(stop_of(now), [this, &now](const nav::Place& p) {
		return valid(p) && !(p.session.empty() && p.workspace == now.workspace);
	});
	if (!to) {
		app_.status("No earlier session or workspace.");
		return;
	}
	go(*to, true);
}

void Places::forward() {
	settle_timer_.cancel();
	if (!(here() == committed_)) settle();
	const nav::Place now = here();
	// a workspace with no session in front, when it is the one shown: going there would change nothing
	const std::optional<nav::Stop> to = history_.forward(stop_of(now), [this, &now](const nav::Place& p) {
		return valid(p) && !(p.session.empty() && p.workspace == now.workspace);
	});
	if (!to) {
		app_.status("No later session or workspace.");
		return;
	}
	go(*to, true);
}

void Places::open_switcher(bool quick) {
	// the place in front now is the list's first (and the one before it selected)
	settle_timer_.cancel();
	if (!(here() == committed_)) settle();
	if (switcher_) switcher_->open(quick);
}

void Places::load() {
	std::string text;
	if (files::read(mru_file(), text)) mru_.from_json(text);
}

void Places::save() {
	std::error_code ec;
	fs::create_directories(mru_file().parent_path(), ec);
	if (files::write(mru_file(), mru_.to_json())) mru_.clean();
}

void Places::save_soon() {
	std::weak_ptr<bool> alive = alive_;
	save_timer_.start(1.0, false, [this, alive] {
		if (const auto a = alive.lock(); a && *a) save();
	});
}

void Places::test(const std::string& what) {
	if (what == "dump") {
		std::fprintf(stderr, "places: here %s\n", describe(here()).c_str());
		std::fprintf(stderr, "places: committed %s\n", describe(committed_).c_str());
		for (size_t i = 0; i < mru_.entries().size() && i < 12; ++i) {
			const nav::Place& p = mru_.entries()[i].place;
			std::fprintf(stderr, "places: mru %zu %s \"%s\"\n", i, describe(p).c_str(), p.session.empty() ? "" : app_.sessions().session_title(p.session).c_str());
		}
		for (const nav::Stop& s : history_.back_stops())
			std::fprintf(stderr, "places: back %s%s\n", describe(s.place).c_str(), s.chat ? (" chat " + describe(*s.chat)).c_str() : "");
		for (const nav::Stop& s : history_.forward_stops())
			std::fprintf(stderr, "places: forward %s%s\n", describe(s.place).c_str(), s.chat ? (" chat " + describe(*s.chat)).c_str() : "");
		std::error_code ec;
		std::fprintf(stderr, "places: mru_file=%d\n", fs::exists(mru_file(), ec) ? 1 : 0);
	} else if (what == "settle") {
		settle_timer_.cancel();
		settle();
	} else if (what == "back") back();
	else if (what == "forward") forward();
	else if (what == "switcher") open_switcher(false);
	else if (what == "switcher:quick") open_switcher(true);
	else if (what == "chat") {
		session::AgentView* v = app_.sessions().presence_view();
		if (!v) {
			std::fprintf(stderr, "places: chat none\n");
			return;
		}
		std::fprintf(stderr, "places: chat key=%s blocks=%zu %s\n", v->key().c_str(), v->session().conversation().size(), describe(v->chat_place()).c_str());
	} else if (what.starts_with("chat:fold:")) { // the n-th tool / thinking card (0-based) opened, as a click does
		session::AgentView* v = app_.sessions().presence_view();
		if (!v) return;
		const auto& blocks = v->session().conversation().blocks();
		int n = std::atoi(what.c_str() + 10);
		session::ViewPlace p = v->chat_place();
		for (size_t i = 0; i < blocks.size(); ++i) {
			if (blocks[i].kind != session::Block::Kind::Tool && blocks[i].kind != session::Block::Kind::Thinking) continue;
			if (n-- > 0) continue;
			p.cards.emplace_back(session::block_ref(blocks, i), !blocks[i].collapsed);
			break;
		}
		v->set_chat_place(p);
	} else if (what == "chat:select") { // the first 12 bytes of the second-to-last user message selected
		session::AgentView* v = app_.sessions().presence_view();
		if (!v) return;
		const auto& blocks = v->session().conversation().blocks();
		session::ViewPlace p = v->chat_place();
		for (size_t i = blocks.size(); i-- > 0;) {
			if (blocks[i].kind != session::Block::Kind::User) continue;
			p.selection = true;
			p.sel_from = p.sel_to = session::block_ref(blocks, i);
			p.sel_from_offset = 0;
			p.sel_to_offset = std::min<size_t>(12, blocks[i].text.size());
			break;
		}
		v->set_chat_place(p);
	} else if (what.starts_with("bench:")) {
		// n switches between the place in front and the one before it, each timed until its tab is in front
		const int n = std::max(1, std::atoi(what.c_str() + 6));
		settle_timer_.cancel();
		settle();
		if (mru_.entries().size() < 2) {
			std::fprintf(stderr, "places: bench needs two places\n");
			return;
		}
		const nav::Place a = mru_.entries()[0].place, b = mru_.entries()[1].place;
		double total = 0.0, worst = 0.0;
		for (int i = 0; i < n; ++i) {
			const nav::Place& to = i % 2 == 0 ? b : a;
			const auto t0 = std::chrono::steady_clock::now();
			go(stop_of(to), false);
			const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
			total += ms;
			worst = std::max(worst, ms);
		}
		std::fprintf(stderr, "places: bench n=%d avg=%.2fms max=%.2fms (%s <-> %s)\n", n, total / n, worst, describe(a).c_str(), describe(b).c_str());
	} else if (switcher_) {
		switcher_->test(what);
	}
}

} // namespace ed
