#include "core/signals_sources.hpp"

#include "activity/activity_hub.hpp"
#include "app/editor_app.hpp"
#include "core/config.hpp"
#include "core/files.hpp"
#include "core/json.hpp"
#include "core/signals.hpp"
#include "editor/document.hpp"
#include "editor/document_manager.hpp"
#include "workspace/workspace.hpp"
#include "workspace/workspaces_panel.hpp"

#include <map>
#include <memory>

namespace ed::signals_sources {

namespace {

struct Seen {
	activity::State state = activity::State::Idle;
	activity::Need need = activity::Need::None;
	bool open = false;
	signals::Signal about; // its vars (session_ended when it is gone from the model)
};

struct State {
	EditorApp* app = nullptr;
	std::shared_ptr<bool> alive;
	int activity_listener = 0;
	std::string workspace_id, workspace_root; // the last workspace_switched said
	std::map<std::string, Seen> sessions;      // by session key: what the activity model said last
};

State& state() {
	static State s;
	return s;
}

bool live() { return state().app && state().alive && *state().alive; }

void session_vars(signals::Signal& sig, const activity::Item& item) {
	sig.vars["session.id"] = item.session;
	sig.vars["session.kind"] = activity::kind_key(item.kind);
	sig.vars["session.bot"] = item.bot_id;
	sig.vars["session.engine"] = item.engine;
	sig.vars["session.title"] = item.title;
	sig.vars["workspace.id"] = item.workspace_id;
	sig.dir = item.folder;
}

void read_activity() {
	State& s = state();
	if (!live()) return;
	const activity::Model& model = s.app->activity().model();
	const activity::Counts counts = model.counts();
	std::map<std::string, Seen> now;
	std::vector<signals::Signal> out;
	for (const activity::Item* item : model.sorted()) {
		if (item->session.empty() || item->kind == activity::Kind::QueuedTask || item->kind == activity::Kind::Conflict) continue;
		Seen seen{ item->state, item->need, item->open, {} };
		session_vars(seen.about, *item);
		now[item->session] = seen;
		const auto before = s.sessions.find(item->session);
		const bool was_open = before != s.sessions.end() && before->second.open;
		if (item->open && !was_open) {
			signals::Signal sig;
			sig.kind = signals::kSessionStarted;
			session_vars(sig, *item);
			out.push_back(std::move(sig));
		} else if (!item->open && was_open) {
			signals::Signal sig;
			sig.kind = signals::kSessionEnded;
			session_vars(sig, *item);
			out.push_back(std::move(sig));
		}
		if (before == s.sessions.end() || before->second.state != item->state || before->second.need != item->need) {
			signals::Signal sig;
			sig.kind = signals::kActivityChanged;
			session_vars(sig, *item);
			sig.vars["activity.state"] = activity::state_key(item->state);
			sig.vars["activity.need"] = activity::need_key(item->need);
			sig.vars["activity.snippet"] = item->snippet;
			sig.vars["counts.needs_you"] = std::to_string(counts.needs_you);
			sig.vars["counts.working"] = std::to_string(counts.working);
			sig.vars["counts.error"] = std::to_string(counts.error);
			sig.vars["counts.unread"] = std::to_string(counts.unread);
			out.push_back(std::move(sig));
		}
	}
	// gone from the model while open: ended
	for (const auto& [key, seen] : s.sessions) {
		if (!seen.open || now.count(key)) continue;
		signals::Signal sig = seen.about;
		sig.kind = signals::kSessionEnded;
		out.push_back(std::move(sig));
	}
	s.sessions = std::move(now);
	for (const signals::Signal& sig : out) signals::emit(sig);
}

} // namespace

void install(EditorApp& app) {
	State& s = state();
	s.app = &app;
	s.alive = std::make_shared<bool>(true);
	const std::weak_ptr<bool> alive = s.alive;
	app.docs().on_opened([alive](Document& doc) {
		const auto a = alive.lock();
		if (!a || !*a || !signals::wanted()) return;
		EditorApp& editor = *state().app;
		signals::Signal sig;
		sig.kind = signals::kFileOpened;
		sig.dir = files::generic(editor.workspace().current_root());
		sig.vars = { { "file.path", files::generic(doc.path()) }, { "file.name", doc.path().filename().string() },
			{ "file.rel", editor.workspace().relative(doc.path()) } };
		signals::emit(sig);
	});
	app.workspace().on_changed([alive](bool) {
		const auto a = alive.lock();
		if (!a || !*a) return;
		State& st = state();
		EditorApp& editor = *st.app;
		const std::string id = editor.workspaces().active_id();
		const std::string root = files::generic(editor.workspace().current_root());
		if (id == st.workspace_id && root == st.workspace_root) return; // the same one (a folder re-read)
		st.workspace_id = id;
		st.workspace_root = root;
		if (!signals::wanted()) return;
		signals::Signal sig;
		sig.kind = signals::kWorkspaceSwitched;
		sig.dir = root;
		sig.vars = { { "workspace.id", id }, { "workspace.root", root }, { "workspace.name", editor.workspaces().name() } };
		signals::emit(sig);
	});
	s.activity_listener = app.activity().model().subscribe([] { read_activity(); });
	Config::on_written = [](const std::string& section, const std::string& key, const Json& value) {
		config_written(section, key, value.is_string() ? value.as_string() : value.dump());
	};
}

void uninstall() {
	State& s = state();
	if (s.alive) *s.alive = false;
	if (s.app && s.activity_listener) s.app->activity().model().unsubscribe(s.activity_listener);
	s.activity_listener = 0;
	Config::on_written = nullptr;
	s.app = nullptr;
}

void config_written(const std::string& section, const std::string& key, const std::string& value) {
	if (!live() || !signals::wanted()) return;
	signals::Signal sig;
	sig.kind = signals::kConfigChanged;
	sig.vars = { { "config.section", section }, { "config.key", key }, { "config.value", value } };
	signals::emit(sig);
}

} // namespace ed::signals_sources
