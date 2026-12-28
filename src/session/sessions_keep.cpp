// Multitasking without losing work (docs/plans/multitasking.md M1): a session tab closed while its bot works
// keeps it running out of the panes (only Stop ends it), the sidebar's TEAM & BOTS rows follow the session
// in front (never a closed or idle one's stale "working… 3s"), the status bar's "needs you" leads to the
// session that waits.
#include "session/sessions.hpp"

#include "app/editor_app.hpp"
#include "core/files.hpp"
#include "core/raven.hpp"
#include "core/toast.hpp"
#include "editor/document_manager.hpp"
#include "session/agent_view.hpp"
#include "session/session_model.hpp"
#include "session/view_state.hpp"
#include "team/team.hpp"
#include "workspace/explorer.hpp"
#include "workspace/workspaces_panel.hpp"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <format>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

namespace ed {

using session::SessionRecord;
using session::Status;

bool Sessions::tab_closing(Rid content) {
	session::AgentView* v = nullptr;
	for (const auto& view : views_) {
		if (view && view->valid() && view->root() == content) {
			v = view.get();
			break;
		}
	}
	if (!v) return false;
	if (!v->keeps_running()) {
		v->save_view_state(); // its composer goes with the tab: what it held is kept for the next opening
		return false;
	}
	// at work: out of the panes as a workspace switch does (after the tab view's close returns), still in
	// AI SESSIONS, WORKSPACES and the inbox; its row's ✕, the toast's Stop end it
	const std::string key = v->key();
	std::weak_ptr<bool> alive = alive_;
	post_ui([this, alive, key] {
		const auto a = alive.lock();
		if (!a || !*a) return;
		session::AgentView* view = view_of(key);
		if (!view || !view->valid()) return;
		view->detach();
		refresh_list();
		app_.explorer().refresh_session_rows();
		if (app_.workspaces().ready()) app_.workspaces().sessions_changed();
		app_.refresh_chrome(); // the TEAM & BOTS rows, the inspector badge: the tab now in front
	});
	const team::Teammate& who = app_.team().who(v->session().agent());
	const SessionRecord* r = record(key);
	app_.toast().show_as(app_.team().texture(who.mascot, who.color), Toast::Kind::Info,
		std::format("{} keeps working in the background{}", who.name, r ? std::string(" \xC2\xB7 ") + session::shown_title(*r) : std::string()), "Stop",
		[this, alive, key] {
			const auto a = alive.lock();
			if (a && *a) session_control(key, 11);
		},
		8.0);
	return true;
}

session::AgentView* Sessions::presence_view() {
	const DocumentManager& docs = app_.docs();
	const Rid tabs = docs.pane(docs.active_pane()).tabs;
	const int active = tabs != R_INVALID_ID ? Rtab_view_get_active(tabs) : -1;
	if (const Rid front = active >= 0 ? Rtab_view_get_tab(tabs, active) : R_INVALID_ID; front != R_INVALID_ID) {
		for (const auto& v : views_) {
			if (v && v->valid() && v->root() == front) return v.get();
		}
	}
	session::AgentView* f = focus_view();
	return f && f->valid() && f->in_panes() ? f : nullptr;
}

void Sessions::sync_presence() {
	if (session::AgentView* v = presence_view()) v->refresh_presence();
	else app_.team().show_presence({}, 0); // no session in front: every row says idle
}

bool Sessions::open_waiting() {
	std::vector<std::string> keys;
	for (const auto& v : views_) {
		if (!v || !v->valid() || !record(v->key())) continue;
		if (v->session().state() == session::AgentSession::State::Waiting || v->session().pending_approvals() > 0) keys.push_back(v->key());
	}
	for (const Live& l : live_) {
		const SessionRecord* r = l.exited ? nullptr : record(l.key);
		if (r && r->status == Status::Waiting && std::find(keys.begin(), keys.end(), l.key) == keys.end()) keys.push_back(l.key);
	}
	if (keys.empty()) return false;
	// again: the next one (the one in front already is)
	size_t next = 0;
	if (const session::AgentView* front = presence_view()) {
		if (const auto it = std::find(keys.begin(), keys.end(), front->key()); it != keys.end())
			next = (static_cast<size_t>(it - keys.begin()) + 1) % keys.size();
	}
	const std::string key = keys[next];
	open_session(key);
	if (session::AgentView* v = view_of(key); v && v->valid() && v->in_panes()) v->show_pending();
	return true;
}

void Sessions::test_multitask(const std::string& what) {
	if (what == "dump") {
		const session::AgentView* front = presence_view();
		std::error_code ec;
		for (const auto& v : views_) {
			if (!v) continue;
			const SessionRecord* r = record(v->key());
			std::fprintf(stderr, "mt:view \"%s\" key=%s valid=%d in_panes=%d state=%d pending=%zu running=%d keeps=%d front=%d draft_file=%d\n",
				r ? session::shown_title(*r).c_str() : "?", v->key().c_str(), v->valid() ? 1 : 0, v->in_panes() ? 1 : 0,
				static_cast<int>(v->session().state()), v->session().pending_approvals(), v->session().running() ? 1 : 0, v->keeps_running() ? 1 : 0,
				v.get() == front ? 1 : 0, fs::exists(session::view_state_file(files::config_dir(), v->key()), ec) ? 1 : 0);
		}
		for (const SessionRecord& r : records_) {
			if (view_of(r.key)) continue;
			std::fprintf(stderr, "mt:saved \"%s\" key=%s draft_file=%d\n", session::shown_title(r).c_str(), r.key.c_str(),
				fs::exists(session::view_state_file(files::config_dir(), r.key), ec) ? 1 : 0);
		}
		std::fprintf(stderr, "mt:presence %s\n", front ? front->key().c_str() : "-");
		for (const auto& [id, text] : app_.team().presence_rows()) std::fprintf(stderr, "mt:team %s \"%s\"\n", id.c_str(), text.c_str());
		std::fprintf(stderr, "mt:records %zu\n", records_.size());
	} else if (what.starts_with("open:")) {
		const std::string title = what.substr(5);
		for (const SessionRecord& r : records_) {
			if (session::shown_title(r) != title) continue;
			const std::string key = r.key;
			open_session(key);
			return;
		}
		std::fprintf(stderr, "mt:open no session \"%s\"\n", title.c_str());
	} else if (what.starts_with("stop:")) { // a session's Stop (its row's ✕, the toast's Stop) by its title
		for (const SessionRecord& r : records_) {
			if (session::shown_title(r) != what.substr(5)) continue;
			const std::string key = r.key;
			session_control(key, 11);
			return;
		}
	} else if (what == "needs") {
		std::fprintf(stderr, "mt:needs %s\n", open_waiting() ? "opened" : "none");
	}
}

} // namespace ed
