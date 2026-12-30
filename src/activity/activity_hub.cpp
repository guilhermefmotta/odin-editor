#include "activity/activity_hub.hpp"

#include "activity/activity_modal.hpp"
#include "agentmsg/agentmsg_center.hpp"
#include "agentmsg/messages.hpp"
#include "app/editor_app.hpp"
#include "core/files.hpp"
#include "editor/document_manager.hpp"
#include "engine/engine.hpp"
#include "flow/flow_center.hpp"
#include "flow/orchestrator.hpp"
#include "inbox/inbox.hpp"
#include "session/agent_protocol.hpp"
#include "session/agent_session.hpp"
#include "session/agent_view.hpp"
#include "session/session_model.hpp"
#include "session/sessions.hpp"
#include "team/team.hpp"
#include "workspace/conflict_sheet.hpp"
#include "workspace/workspace_changes.hpp"
#include "workspace/workspaces_panel.hpp"

#include "workspace/conflict_resolver.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <format>
#include <string_view>

namespace ed {

using activity::Item;
using activity::Kind;
using activity::Need;
using activity::State;

namespace {

int64_t now_seconds() {
	return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

fs::path seen_path() { return files::config_dir() / "activity.json"; }

// one line, at most `max` bytes (cut at a character's start)
std::string one_line(std::string_view text, size_t max = 140) {
	while (!text.empty() && (text.front() == '\n' || text.front() == ' ' || text.front() == '\r')) text.remove_prefix(1);
	std::string out(text.substr(0, text.find('\n')));
	for (char& c : out) {
		if (c == '\t' || c == '\r') c = ' ';
	}
	if (out.size() > max) {
		size_t cut = max;
		while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xC0) == 0x80) --cut;
		out = out.substr(0, cut) + "\xE2\x80\xA6";
	}
	return out;
}

std::string prompt_line(const activity::Prompt& p) {
	if (p.question) return "asks: " + one_line(p.why.empty() ? p.arg : p.why, 100);
	if (p.elicitation) return std::format("{} asks for input", p.tool);
	return std::format("{}: {}", p.tool, one_line(p.arg.empty() ? p.why : p.arg, 100));
}

bool busy_state(session::AgentSession::State st) {
	return st == session::AgentSession::State::Starting || st == session::AgentSession::State::Working || st == session::AgentSession::State::Waiting;
}

// a delegation / flow step reports to its caller: its end is no news of its own
bool reports_to_caller(Kind k) { return k == Kind::Delegation || k == Kind::FlowStep; }

} // namespace

ActivityHub::ActivityHub(EditorApp& app) : Module(app) {}
ActivityHub::~ActivityHub() { *alive_ = false; }

void ActivityHub::init() {
	load_seen();
	app_.commands().add("activity.show", "Activity\xE2\x80\xA6 (every bot in every workspace: what needs you first)", "Mod+Alt+A", [this] { open_modal(); });
	app_.commands().add("activity.needs_you", "Activity: Next Bot That Needs You", "", [this] {
		flush();
		for (const Item* i : model_.sorted()) {
			if (i->state == State::NeedsYou) {
				act(i->id, "open");
				return;
			}
		}
		app_.status("No bot needs you now.");
	});
	auto alive = std::weak_ptr<bool>(alive_);
	// a session said something changed (any session, a flow, a queue): the cheap signals of every open
	// session again (a session whose state moved is read again in full), the queued lists again
	app_.sessions().on_activity([this, alive] {
		const auto a = alive.lock();
		if (!a || !*a) return;
		all_dirty_ = true;
		sources_dirty_ = true;
		schedule();
	});
	app_.agentmsg().listen([this, alive] {
		if (const auto a = alive.lock(); a && *a) sources_changed();
	});
	// a ledger changed: its conflicts again (two writers on one file, B3c)
	app_.workspace_changes().on_changed([this, alive] {
		if (const auto a = alive.lock(); !a || !*a) return;
		conflicts_dirty_ = true;
		schedule();
	});
	// Odin merging one by itself (workspace/conflict_resolver): working, then done
	ConflictResolver::of(app_).on_changed([this, alive] {
		if (const auto a = alive.lock(); !a || !*a) return;
		conflicts_dirty_ = true;
		schedule();
	});
	pill_button_ = app_.widget("tb.activity");
	tick_timer_.start(1.0, true, [this] { tick(); });
	modal_ = std::make_unique<ActivityModal>(app_, *this);
	model_.subscribe([this] {
		apply_shell();
		if (modal_) modal_->changed();
	});
	schedule();
}

void ActivityHub::shutdown() {
	*alive_ = false;
	flush_timer_.cancel();
	tick_timer_.cancel();
	save_timer_.cancel();
	save_seen();
	if (!badge_.empty()) Rtaskbar_set_badge("");
}

// ---- sources ----

void ActivityHub::schedule() {
	if (!*alive_ || flush_timer_.active()) return; // (after shutdown: the sessions closing say nothing more)
	flush_timer_.start(0.15, false, [this] { flush(); });
}

void ActivityHub::touch(const std::string& key) {
	if (key.empty()) return;
	dirty_.insert(key);
	schedule();
}

void ActivityHub::closed(const std::string& key) {
	if (key.empty() || !*alive_) return;
	tracks_.erase(key);
	dirty_.erase(key);
	update_record(key);
	model_.notify();
}

void ActivityHub::set_asks(const std::string& source, const std::map<std::string, int>& per_session) {
	auto& now = asks_[source];
	if (now == per_session) return;
	std::set<std::string> keys;
	for (const auto& [k, n] : now) keys.insert(k);
	for (const auto& [k, n] : per_session) keys.insert(k);
	now = per_session;
	for (const std::string& k : keys) touch(k);
}

void ActivityHub::sources_changed() {
	sources_dirty_ = true;
	schedule();
}

void ActivityHub::flush() {
	flush_timer_.cancel();
	Sessions& sessions = app_.sessions();
	std::set<std::string> open;
	for (session::AgentView* v : sessions.open_views()) {
		if (!v || !v->valid()) continue;
		open.insert(v->key());
		const bool known = tracks_.count(v->key()) > 0;
		const bool touched = dirty_.count(v->key()) > 0;
		if (touched || all_dirty_ || !known) update_session(*v, touched || !known);
	}
	// what was a session and is no longer open: kept while it has news (its record), else gone
	std::vector<std::string> gone;
	for (const Item* i : model_.sorted()) {
		if (!i->session.empty() && i->kind != Kind::QueuedTask && !open.count(i->session) && (i->open || dirty_.count(i->session))) gone.push_back(i->session);
	}
	for (const std::string& k : dirty_) {
		if (!open.count(k) && std::find(gone.begin(), gone.end(), k) == gone.end()) gone.push_back(k);
	}
	for (const std::string& k : gone) {
		if (const auto it = tracks_.find(k); it != tracks_.end())
			for (const std::string& b : it->second.bots) model_.remove(b);
		tracks_.erase(k);
		update_record(k);
	}
	// the closed sessions with news (finished / failed, not seen) once WORKSPACES knows the workspaces
	if (seen_loaded_pending_ && app_.workspaces().ready()) {
		seen_loaded_pending_ = false;
		for (const auto& [k, e] : seen_.entries()) {
			if (!open.count(k)) update_record(k);
		}
	}
	dirty_.clear();
	all_dirty_ = false;
	if (sources_dirty_) list_queued();
	sources_dirty_ = false;
	if (conflicts_dirty_ && app_.workspaces().ready()) {
		conflicts_dirty_ = false;
		list_conflicts();
	}
	if (seen_.dirty() && !save_timer_.active()) save_timer_.start(2.0, false, [this] { save_seen(); });
	if (!model_.notify()) apply_shell();
}

bool ActivityHub::visible(const session::AgentView& v) const {
	if (!Rwindow_is_active(app_.window())) return false;
	const DocumentManager& docs = app_.docs();
	for (int p = 0; p < DocumentManager::kPanes; ++p) {
		if (p > 0 && !docs.split_visible()) break;
		const Rid tabs = docs.pane(p).tabs;
		if (tabs == R_INVALID_ID) continue;
		const int at = Rtab_view_get_active(tabs);
		if (at >= 0 && Rtab_view_get_tab(tabs, at) == v.root()) return true;
	}
	return false;
}

void ActivityHub::update_session(session::AgentView& v, bool scan) {
	Sessions& sessions = app_.sessions();
	session::AgentSession& s = v.session();
	const std::string key = v.key();
	Track& t = tracks_[key];
	const bool first = t.state < 0;
	const auto st = v.state(); // of every engine it runs on
	const bool busy = busy_state(st) || v.busy();
	if (!first && static_cast<int>(st) != t.state) scan = true;
	const int64_t now = now_seconds();

	Item item;
	item.id = key;
	item.session = key;
	item.open = true;
	// its kind: who started it
	const std::string origin = sessions.origin_of(key);
	if (origin == "flow") {
		flow::Orchestrator& orch = app_.flows().orchestrator();
		if (const flow::Delegation* d = orch.delegation_of_session(key)) {
			item.kind = d->args.fork ? Kind::Fork : d->args.direct ? Kind::DirectRun : Kind::Delegation;
			item.caller = d->caller;
		} else {
			item.kind = Kind::FlowStep;
			if (const std::string g = orch.graph_session_of(key); g != key) item.caller = g;
		}
	} else if (!origin.empty() || sessions.is_background(key)) {
		item.kind = Kind::Routine;
	}

	if (scan) {
		// the prompts that wait (not another session's prompt shown here: that one is the other's item)
		t.prompts.clear();
		const auto& blocks = s.conversation().blocks();
		for (size_t i = 0; i < blocks.size(); ++i) {
			const session::Block& b = blocks[i];
			if (b.kind != session::Block::Kind::Approval || b.answer != session::Block::Answer::Pending ||
				(!b.forward_key.empty() && session::session_of(b.forward_key) != key)) // (another engine of this session's: here)
				continue;
			activity::Prompt p;
			p.block = i;
			p.tool = b.tool_name;
			p.arg = b.tool_arg;
			p.why = b.text;
			p.agent = b.agent;
			p.question = b.tool_name == session::kAskTool;
			if (p.question) { // what it asks, for the lists
				const std::vector<session::AskQuestion> asked = session::ask_questions(b.input_json);
				if (!asked.empty()) p.why = asked.front().question + (asked.size() > 1 ? std::format(" (+{} more)", asked.size() - 1) : "");
			}
			p.elicitation = b.request_kind == "elicitation";
			p.when = b.when;
			t.prompts.push_back(std::move(p));
		}
		// its last words in the last turn (an error first)
		t.said.clear();
		std::string error;
		for (size_t i = blocks.size(); i-- > 0;) {
			const session::Block& b = blocks[i];
			if (b.kind == session::Block::Kind::User) break;
			if (b.kind == session::Block::Kind::Error && error.empty()) error = one_line(b.text);
			if (b.kind == session::Block::Kind::Text && b.agent.empty() && t.said.empty()) t.said = one_line(b.text);
		}
		if (!error.empty()) t.error = error;
		else if (!busy) t.error.clear();
	}

	// a turn started / ended since the last look
	if (!first && busy && !t.busy) {
		seen_.started(key);
		sessions.clear_waiting(key); // it was told something: what it waited for is over
	}
	if (!first && !busy && t.busy && !reports_to_caller(item.kind) && !s.stopped_by_user() && !v.paused()) {
		const bool died = st == session::AgentSession::State::Exited;
		const bool failed = died || s.conversation().last_turn().error || !t.error.empty();
		if (died && t.error.empty()) t.error = "the engine stopped mid-turn";
		seen_.finished(key, now, failed);
		if (visible(v)) seen_.seen(key, now);
	}
	t.busy = busy;
	t.state = static_cast<int>(st);

	activity::Signals sig;
	sig.busy = busy;
	sig.prompts = t.prompts.size();
	sig.question = !t.prompts.empty() && t.prompts.front().question;
	bool worktree_wait = false; // a run in a worktree of its own (M8, flow/flow_worktree.cpp) waits for Apply / Discard
	for (const auto& [source, per] : asks_) {
		if (const auto it = per.find(key); it != per.end() && it->second > 0) {
			sig.asks += it->second;
			if (source == "deferred") sig.deferred = true;
			if (source == "worktree") worktree_wait = true;
		}
	}
	const Sessions::AgentStatus* status = sessions.session_status(key);
	sig.status_waiting = status && status->state == "waiting";
	sig.paused = v.paused();
	sig.auto_resume = v.resume_at() > 0;
	const std::string stall = v.stalled();
	sig.stuck = !stall.empty();
	sig.failed = seen_.failed_unread(key);
	sig.unread = seen_.unread(key);
	item.state = activity::derive(sig, &item.need);
	item.prompts = t.prompts;

	// who: the bot it runs as, the engine / model that actually run it
	const team::Teammate& who = app_.team().who(s.agent());
	item.bot_id = s.agent();
	item.bot_name = s.agent().empty() ? std::string("Agent") : who.name;
	item.emoji = who.emoji;
	item.mascot = who.mascot;
	item.color = who.color;
	item.engine = engine::record_engine(s.engine_id());
	item.model = s.model();
	if (const std::vector<session::AgentSession*> all = v.all_sessions(); all.size() > 1)
		for (const session::AgentSession* e : all) item.engines.push_back(engine::Registry::get().short_name(e->engine_id()));
	const session::SessionRecord* rec = sessions.find_record(key);
	item.title = rec ? session::shown_title(*rec) : session::derive_title(s.conversation().title());
	if (item.title.empty()) item.title = "New session";
	item.folder = files::generic(s.cwd());
	item.workspace_id = sessions.workspace_of_session(key);
	if (app_.workspaces().ready())
		if (const wslist::Entry* e = item.workspace_id.empty() ? nullptr : app_.workspaces().list().find(item.workspace_id)) item.workspace_name = e->name;
	if (const activity::SeenStore::Entry* e = seen_.find(key)) {
		item.finished_at = e->finished_at;
		item.seen_at = e->seen_at;
	}

	// what it does now
	const session::Activity& act = s.conversation().activity();
	switch (item.state) {
	case State::NeedsYou:
		if (!t.prompts.empty()) item.snippet = prompt_line(t.prompts.front()) + (t.prompts.size() > 1 ? std::format(" (+{})", t.prompts.size() - 1) : "");
		else if (item.need == Need::Limit) item.snippet = v.paused_label();
		else if (item.need == Need::Status && status) item.snippet = "waits: " + one_line(status->text, 100);
		else if (item.need == Need::Deferred) item.snippet = "asks to show you something (waits in its workspace)";
		else if (worktree_wait) item.snippet = "a run's changes wait in its worktree (Apply changes or Discard on its card)";
		else item.snippet = "asks you (a tool's question / approval)";
		break;
	case State::Error: item.snippet = t.error.empty() ? std::string("the last turn failed") : t.error; break;
	case State::Stuck: item.snippet = one_line(stall, 120); break;
	case State::Working: {
		item.snippet = act.label(act.phase_since());
		if (item.snippet.empty()) item.snippet = "working\xE2\x80\xA6";
		if (const std::string plan = act.plan_line(); !plan.empty()) item.snippet += " \xC2\xB7 " + plan;
		break;
	}
	case State::Queued: item.snippet = v.paused() ? v.paused_label() : std::string("queued"); break;
	case State::DoneUnread: item.snippet = t.said.empty() ? std::string("finished") : "\xE2\x80\x9C" + t.said + "\xE2\x80\x9D"; break;
	case State::Idle: item.snippet = t.said; break;
	}
	// since: when this state began (kept while it stays)
	if (first || item.state != t.shown || t.since == 0) {
		t.shown = item.state;
		t.since = now;
		if (item.state == State::Working && act.turn_since() > 0.0)
			t.since = now - static_cast<int64_t>(std::max(0.0, session::Activity::now() - act.turn_since()));
		if (item.state == State::NeedsYou && !t.prompts.empty() && t.prompts.front().when > 0) t.since = t.prompts.front().when;
		if (item.state == State::DoneUnread || item.state == State::Error) t.since = item.finished_at > 0 ? item.finished_at : now;
	}
	item.since = t.since;
	// the bots it runs now (an Agent call to another teammate: Gito committing for Maestro) run inside
	// this session: each gets a row of its own, working, so a bot at work never reads idle. A click
	// goes to this session; not a session of its own (no "N sessions", no Stop of its caller)
	std::vector<std::string> bots;
	if (busy) {
		const double clock_now = session::Activity::now();
		for (const session::SideTask& task : act.tasks()) {
			if (task.state != session::SideTask::State::Running || task.kind != session::SideTask::Kind::Agent) continue;
			const team::Teammate* bot = app_.team().find(task.agent_type);
			if (!bot || bot->id == s.agent()) continue;
			Item sub;
			sub.id = key + "#bot:" + (task.tool_use_id.empty() ? task.task_id : task.tool_use_id);
			sub.kind = Kind::Delegation;
			sub.caller = key;
			sub.session = key;
			sub.open = false;
			sub.state = State::Working;
			sub.bot_id = bot->id;
			sub.bot_name = bot->name;
			sub.emoji = bot->emoji;
			sub.mascot = bot->mascot;
			sub.color = bot->color;
			sub.engine = item.engine;
			sub.title = task.description.empty() ? item.title : task.description;
			sub.snippet = task.doing.empty() ? std::string("working\xE2\x80\xA6") : task.doing;
			sub.folder = item.folder;
			sub.workspace_id = item.workspace_id;
			sub.workspace_name = item.workspace_name;
			sub.since = task.started > 0.0 ? now - static_cast<int64_t>(std::max(0.0, clock_now - task.started)) : now;
			bots.push_back(sub.id);
			model_.upsert(std::move(sub));
		}
	}
	for (const std::string& old : t.bots) {
		if (std::find(bots.begin(), bots.end(), old) == bots.end()) model_.remove(old);
	}
	t.bots = std::move(bots);
	model_.upsert(std::move(item));
}

void ActivityHub::update_record(const std::string& key) {
	const bool news = seen_.unread(key) || seen_.failed_unread(key);
	const session::SessionRecord* r = news ? app_.sessions().find_record(key) : nullptr;
	if (!r) {
		if (const Item* i = model_.find(key); i && i->kind != Kind::QueuedTask) model_.remove(key);
		return;
	}
	Item item;
	item.id = key;
	item.session = key;
	item.open = false;
	activity::Signals sig;
	sig.failed = seen_.failed_unread(key);
	sig.unread = seen_.unread(key);
	item.state = activity::derive(sig, &item.need);
	const team::Teammate& who = app_.team().who(r->agent);
	item.bot_id = r->agent;
	item.bot_name = r->agent.empty() ? std::string("Agent") : who.name;
	item.emoji = who.emoji;
	item.mascot = who.mascot;
	item.color = who.color;
	item.engine = engine::record_engine(r->engine);
	item.model = r->model;
	item.title = session::shown_title(*r);
	item.folder = r->cwd.empty() ? r->repo : r->cwd;
	item.workspace_id = app_.sessions().workspace_of_session(key);
	if (app_.workspaces().ready())
		if (const wslist::Entry* e = item.workspace_id.empty() ? nullptr : app_.workspaces().list().find(item.workspace_id)) item.workspace_name = e->name;
	const activity::SeenStore::Entry* e = seen_.find(key);
	item.finished_at = e ? e->finished_at : 0;
	item.seen_at = e ? e->seen_at : 0;
	item.since = item.finished_at;
	item.snippet = item.state == State::Error ? std::string("the last turn failed (tab closed)") : std::string("finished (tab closed)");
	if (const Item* old = model_.find(key); old && !old->snippet.empty() && old->state == item.state) item.snippet = old->snippet;
	model_.upsert(std::move(item));
}

void ActivityHub::list_queued() {
	std::vector<std::string> keep;
	Sessions& sessions = app_.sessions();
	auto place = [&](Item& item, const std::string& from_session, const std::string& cwd) {
		item.workspace_id = from_session.empty() ? std::string() : sessions.workspace_of_session(from_session);
		if (item.workspace_id.empty() && !cwd.empty()) item.workspace_id = sessions.workspace_for(fs::path(cwd));
		if (app_.workspaces().ready())
			if (const wslist::Entry* e = item.workspace_id.empty() ? nullptr : app_.workspaces().list().find(item.workspace_id)) item.workspace_name = e->name;
	};
	auto face = [&](Item& item, const std::string& bot) {
		const team::Teammate& who = app_.team().who(bot);
		item.bot_id = bot;
		item.bot_name = bot.empty() ? std::string("Agent") : who.name;
		item.emoji = who.emoji;
		item.mascot = who.mascot;
		item.color = who.color;
	};
	const int64_t now = now_seconds();
	// the orchestrator's launches that wait for a slot
	size_t n = 0;
	// same order as queued_requests(): the claims' / folder limit's reason a launch waits
	const std::vector<flow::Orchestrator::Queued> why = app_.flows().orchestrator().queued();
	for (const flow::LaunchRequest& r : app_.flows().orchestrator().queued_requests()) {
		const std::string reason = n < why.size() ? why[n].reason : std::string();
		Item item;
		item.id = std::format("queued:flow:{}", r.node_id.empty() ? std::to_string(n) : r.node_id);
		++n;
		item.kind = Kind::QueuedTask;
		item.state = State::Queued;
		item.caller = r.caller;
		face(item, r.teammate);
		item.engine = engine::record_engine(r.engine);
		item.model = r.model;
		item.title = r.title.empty() ? one_line(r.prompt, 80) : r.title;
		item.folder = r.cwd;
		item.snippet = !reason.empty() ? reason
			: std::format("waits for a slot ({} at once)", app_.flows().orchestrator().max_parallel());
		place(item, r.caller, r.cwd);
		const Item* old = model_.find(item.id);
		item.since = old ? old->since : now;
		keep.push_back(item.id);
		model_.upsert(std::move(item));
	}
	// the bots' queues
	const agentmsg::QueueStore& store = app_.agentmsg().router().store();
	for (const auto& [owner, q] : store.queues()) {
		size_t position = 0;
		for (const agentmsg::QueueItem& qi : q.items) {
			if (qi.archived || agentmsg::finished(qi.state) || qi.state == agentmsg::ItemState::Running) continue;
			++position;
			Item item;
			item.id = "queued:amsg:" + qi.id;
			item.kind = Kind::QueuedTask;
			item.state = State::Queued;
			item.caller = qi.from_session;
			face(item, owner);
			item.engine = qi.engine;
			item.model = qi.model;
			item.title = one_line(qi.task, 80);
			item.folder = qi.cwd;
			const std::string& name = item.bot_name;
			item.snippet = qi.state == agentmsg::ItemState::Paused ? std::string("paused in ") + name + "'s queue"
				: q.paused ? std::string("in ") + name + "'s paused queue"
						   : std::format("#{} in {}'s queue", position, name);
			item.since = qi.created > 0 ? qi.created : now;
			place(item, qi.from_session, qi.cwd);
			keep.push_back(item.id);
			model_.upsert(std::move(item));
		}
	}
	model_.retain("queued:", keep);
}

void ActivityHub::list_conflicts() {
	std::vector<std::string> keep;
	Sessions& sessions = app_.sessions();
	for (const WorkspaceChanges::Conflict& c : app_.workspace_changes().conflicts()) {
		Item item;
		item.id = std::format("conflict:{}:{}", c.workspace, c.path);
		item.kind = Kind::Conflict;
		item.state = State::NeedsYou;
		item.need = Need::Conflict;
		item.caller = c.session;
		item.workspace_id = c.workspace;
		if (const wslist::Entry* e = app_.workspaces().list().find(c.workspace)) item.workspace_name = e->name;
		item.folder = files::generic(fs::path(c.path).parent_path());
		const std::string bot_b = !c.bot.empty() ? c.bot : sessions.find_record(c.session) ? sessions.find_record(c.session)->agent : std::string();
		const std::string bot_a = !c.with_bot.empty() ? c.with_bot : sessions.find_record(c.with) ? sessions.find_record(c.with)->agent : std::string();
		const team::Teammate& who = app_.team().who(bot_b);
		item.bot_id = bot_b;
		item.bot_name = bot_b.empty() ? std::string("Agent") : who.name;
		item.emoji = who.emoji;
		item.mascot = who.mascot;
		item.color = who.color;
		const std::string name_a = bot_a.empty() ? std::string("another bot") : app_.team().who(bot_a).name;
		std::string where;
		if (!c.with_workspace.empty()) {
			const wslist::Entry* o = app_.workspaces().list().find(c.with_workspace);
			where = std::format(" (workspace {})", o && !o->name.empty() ? o->name : c.with_workspace);
		}
		const std::string file = fs::path(c.path).filename().string();
		item.title = std::format("{} \xC2\xB7 conflict", file);
		item.snippet = std::format("needs you: conflict \xC2\xB7 {} and {}{} both changed {} at the same time", item.bot_name, name_a, where, file);
		item.since = c.since / 1000;
		// what Odin tried before it gave up (its resolver bots' attempts, why each was not accepted)
		if (const std::string tried = ConflictResolver::of(app_).history(c.workspace, c.path); !tried.empty())
			item.snippet += " \xC2\xB7 Odin tried: " + tried;
		// Odin merges it by itself ([agents] conflicts = auto): at work, not the user's
		if (const auto st = ConflictResolver::of(app_).status(c.workspace, c.path)) {
			item.state = State::Working;
			item.need = Need::None;
			item.snippet = st->text;
			if (!st->bot.empty()) {
				const team::Teammate& r = app_.team().who(st->bot);
				item.bot_id = st->bot;
				item.bot_name = r.name;
				item.emoji = r.emoji;
				item.mascot = r.mascot;
				item.color = r.color;
			}
		}
		keep.push_back(item.id);
		model_.upsert(std::move(item));
	}
	model_.retain("conflict:", keep);
	// what it merged lately: done, for the user's final review ("merged:<ws>:<path>")
	std::vector<std::string> done;
	for (const ConflictResolver::Done& d : ConflictResolver::of(app_).recent()) {
		Item item;
		item.id = std::format("merged:{}:{}", d.workspace, d.path);
		item.kind = Kind::Conflict;
		item.state = State::DoneUnread;
		item.workspace_id = d.workspace;
		if (const wslist::Entry* e = app_.workspaces().list().find(d.workspace)) item.workspace_name = e->name;
		item.folder = files::generic(fs::path(d.path).parent_path());
		const team::Teammate& who = app_.team().who(d.bot.empty() ? std::string("maestro") : d.bot);
		item.bot_id = d.bot;
		item.bot_name = d.bot.empty() ? std::string("Odin") : who.name;
		item.emoji = who.emoji;
		item.mascot = who.mascot;
		item.color = who.color;
		item.title = std::format("{} \xC2\xB7 merged", fs::path(d.path).filename().string());
		item.snippet = d.text + " \xC2\xB7 ready for your review";
		item.since = d.at;
		done.push_back(item.id);
		model_.upsert(std::move(item));
	}
	model_.retain("merged:", done);
	// a worktree's files merged with the folder's (its Apply refused by git): at work, or the user's
	std::vector<std::string> wt;
	for (const ConflictResolver::WorktreeItem& w : ConflictResolver::of(app_).worktree_items()) {
		Item item;
		item.id = std::format("wtconflict:{}:{}", w.name, w.rel);
		item.kind = Kind::Conflict;
		const bool failed = w.state == "failed";
		item.state = failed ? State::NeedsYou : State::Working;
		item.need = failed ? Need::Conflict : Need::None;
		item.session = w.session;
		item.workspace_id = w.workspace;
		if (const wslist::Entry* e = app_.workspaces().list().find(w.workspace)) item.workspace_name = e->name;
		item.folder = files::generic(fs::path(w.path).parent_path());
		const team::Teammate& who = app_.team().who(w.bot.empty() ? std::string("maestro") : w.bot);
		item.bot_id = w.bot;
		item.bot_name = w.bot.empty() ? std::string("Odin") : who.name;
		item.emoji = who.emoji;
		item.mascot = who.mascot;
		item.color = who.color;
		item.title = std::format("{} \xC2\xB7 {}", fs::path(w.rel).filename().string(), failed ? "conflict (worktree)" : "merging (worktree)");
		item.snippet = failed ? "needs you: conflict \xC2\xB7 " + w.text : w.text;
		item.since = w.since;
		wt.push_back(item.id);
		model_.upsert(std::move(item));
	}
	model_.retain("wtconflict:", wt);
}

void ActivityHub::tick() {
	// who looks at what: a session shown 1 s is seen
	std::string shown;
	for (session::AgentView* v : app_.sessions().open_views()) {
		if (v && v->valid() && visible(*v)) {
			shown = v->key();
			break;
		}
	}
	const int64_t now = now_seconds();
	if (shown != looking_) {
		looking_ = shown;
		looking_since_ = now;
	} else if (!shown.empty() && now - looking_since_ >= 1) {
		if (seen_.unread(shown) || seen_.failed_unread(shown)) {
			seen_.seen(shown, now);
			touch(shown);
		}
	}
	// the cheap signals (stalled, paused, a state that moved) of the open sessions
	all_dirty_ = true;
	flush();
}

// ---- acting ----

void ActivityHub::mark_read(const std::string& key) {
	if (key.empty()) return;
	seen_.seen(key, now_seconds());
	touch(key);
	flush();
}

bool ActivityHub::act(const std::string& id, const std::string& action) {
	flush();
	const Item* found = model_.find(id);
	if (!found) return false;
	const Item item = *found; // (acting may change the model)
	Sessions& sessions = app_.sessions();
	std::fprintf(stderr, "[test] activity: act %s on %s (%s)\n", action.c_str(), id.c_str(), activity::state_key(item.state));
	if (action == "allow" || action == "deny") {
		if (item.prompts.empty()) {
			if (item.need == Need::McpAsk || item.need == Need::Deferred) return act(id, "open");
			return false;
		}
		const activity::Prompt& p = item.prompts.front();
		if (p.question) return act(id, "answer");
		sessions.answer_prompt(item.session, p.block, action == "allow");
		touch(item.session);
		flush();
		return true;
	}
	if (action == "answer") {
		// the question's dialog, over what is on screen; what has none (a permission, a deferred request) is opened
		if (item.need != Need::Question && item.need != Need::Status) return act(id, "open");
		if (modal_) modal_->close();
		if (sessions.answer_dialog(item.session)) return true;
		return act(id, "open");
	}
	if (action == "stop") {
		if (item.kind == Kind::QueuedTask) {
			if (!id.starts_with("queued:amsg:")) return false;
			std::string error;
			const bool ok = app_.agentmsg().router().cancel(id.substr(12), error);
			if (!ok && !error.empty()) app_.status("{}", error);
			sources_changed();
			return ok;
		}
		if (!item.open || !sessions.session_view(item.session)) return false;
		sessions.session_control(item.session, 10);
		touch(item.session);
		return true;
	}
	if (action == "read" && id.starts_with("merged:")) {
		const std::string rest = id.substr(7);
		const size_t colon = rest.find(':');
		if (colon == std::string::npos) return false;
		ConflictResolver::of(app_).dismiss(rest.substr(0, colon), rest.substr(colon + 1));
		return true;
	}
	if (action == "read") {
		if (item.session.empty()) return false;
		if (item.need == Need::Status) sessions.clear_waiting(item.session);
		mark_read(item.session);
		return true;
	}
	if (action == "open") {
		if (modal_) modal_->close();
		if (item.kind == Kind::Conflict && id.starts_with("wtconflict:")) {
			// a worktree's file: its resolver's session while it works, else its best attempt (the user's to finish)
			if (!item.session.empty()) {
				sessions.open_session(item.session);
				return true;
			}
			const std::string rest = id.substr(11);
			const size_t colon = rest.find(':');
			for (const ConflictResolver::WorktreeItem& w : ConflictResolver::of(app_).worktree_items())
				if (colon != std::string::npos && w.name == rest.substr(0, colon) && w.rel == rest.substr(colon + 1)) {
					if (!w.attempt.empty()) app_.docs().open(fs::path(w.attempt));
					app_.flows().open_worktrees();
					return true;
				}
			return false;
		}
		if (item.kind == Kind::Conflict && id.starts_with("merged:")) {
			// "merged:<ws>:<path>": how Odin merged it (Compare Writers, read only)
			const std::string rest = id.substr(7);
			const size_t colon = rest.find(':');
			if (colon == std::string::npos) return false;
			return ConflictSheet::of(app_).open_merged(rest.substr(colon + 1), rest.substr(0, colon));
		}
		if (item.kind == Kind::Conflict) {
			// "conflict:<ws>:<path>": Compare Writers in its workspace (switched to when not shown)
			const std::string rest = id.substr(9);
			const size_t colon = rest.find(':');
			if (colon == std::string::npos) return false;
			return ConflictSheet::of(app_).open(rest.substr(colon + 1), rest.substr(0, colon));
		}
		if (item.kind == Kind::QueuedTask) {
			if (id.starts_with("queued:amsg:")) app_.agentmsg().open_queue(item.bot_id);
			else if (!item.caller.empty()) sessions.open_session(item.caller);
			return true;
		}
		if (const auto w = asks_.find("worktree"); item.need == Need::McpAsk && item.prompts.empty() && w != asks_.end() && w->second.count(item.session)) {
			sessions.open_session(item.session); // its run's card (Apply changes / Discard) is in its chat
			return true;
		}
		if (item.need == Need::McpAsk && item.prompts.empty()) {
			app_.inbox().open();
			return true;
		}
		// a delegated bot's prompt: its card in the caller's chat; else its own tab (its workspace first)
		if (!item.prompts.empty() && app_.flows().jump_to_prompt(item.session)) return true;
		sessions.open_session(item.session);
		if (!item.prompts.empty() && sessions.session_view(item.session)) sessions.session_control(item.session, 14);
		return true;
	}
	return false;
}

void ActivityHub::open_modal() {
	flush();
	if (modal_) modal_->open();
}

bool ActivityHub::modal_open() const { return modal_ && modal_->is_open(); }

// ---- the pill, the Dock ----

void ActivityHub::apply_shell() {
	const activity::Counts c = model_.counts();
	if (pill_button_ == R_INVALID_ID || !Rwidget_is_valid(pill_button_)) pill_button_ = app_.widget("tb.activity");
	std::string text = activity::pill_text(c);
	const bool idle = text.empty();
	if (idle) text = "\xE2\x9C\xA6"; // ✦, dim: nothing runs
	if (pill_button_ != R_INVALID_ID && text != pill_) {
		pill_ = text;
		set_visible(pill_button_, !idle); // nothing runs: nothing to say
		std::string said = "Bots:";
		if (c.needs_you) said += std::format(" {} waiting for you,", c.needs_you);
		if (c.stuck + c.error) said += std::format(" {} stuck or failed,", c.stuck + c.error);
		if (c.working) said += std::format(" {} working,", c.working);
		if (said.back() != ',') said += " finished or queued,";
		said.pop_back();
		Rwidget_set_accessible_name(pill_button_, said.c_str());
		// its color: amber when a bot needs you, red when one is stuck / failed, green while they work, cyan
		// for finished-unread / queued, dim when nothing runs
		const char* tone = c.needs_you > 0 ? "amber" : c.stuck + c.error > 0 ? "red" : c.working > 0 ? "emerald" : idle ? "" : "cyan";
		const Rid label = Rwidget_find(pill_button_, "tb.activity.text");
		const Rid chip = Rwidget_find(pill_button_, "tb.activity.chip");
		if (label != R_INVALID_ID) {
			set_text(label, text);
			for (const char* t : { "amber", "red", "emerald", "cyan" }) set_class(label, ("t-" + std::string(t)).c_str(), std::string_view(tone) == t);
			set_class(label, "dim", idle);
		}
		if (chip != R_INVALID_ID) {
			for (const char* t : { "amber", "red", "emerald", "cyan" }) set_class(chip, ("chip-" + std::string(t)).c_str(), std::string_view(tone) == t);
			set_class(chip, "chip", idle);
		}
		std::string tip = "Activity (Mod+Alt+A): every bot in every workspace \xC2\xB7 right click: Team, Bots Board";
		if (!idle) {
			tip += "\n";
			if (c.needs_you) tip += std::format("\n\xE2\x97\x86 {} need{} you", c.needs_you, c.needs_you == 1 ? "s" : "");
			if (c.working) tip += std::format("\n\xE2\x97\x8F {} working", c.working);
			if (c.unread) tip += std::format("\n\xE2\x9C\x93 {} finished, not seen yet", c.unread);
			if (c.stuck) tip += std::format("\n! {} may be stuck", c.stuck);
			if (c.error) tip += std::format("\n! {} failed", c.error);
			if (c.queued) tip += std::format("\n\xE2\x98\xB0 {} queued", c.queued);
		}
		Rwidget_set_tooltip(pill_button_, tip.c_str());
	}
	// the Dock: how many need the user, while the window is not in front
	const std::string badge = !Rwindow_is_active(app_.window()) && c.needs_you > 0 ? std::to_string(c.needs_you) : std::string();
	if (badge != badge_) {
		badge_ = badge;
		Rtaskbar_set_badge(badge.c_str());
	}
}

// ---- persistence ----

void ActivityHub::load_seen() {
	std::string text;
	if (files::read(seen_path(), text)) seen_.from_json(text);
	seen_.prune(now_seconds(), 7 * 24 * 3600);
	seen_loaded_pending_ = true;
}

void ActivityHub::save_seen() {
	if (!seen_.dirty()) return;
	files::write(seen_path(), seen_.to_json());
	seen_.clean();
}

// ---- tests ----

void ActivityHub::test(const std::string& what) {
	flush();
	if (what == "dump") {
		const activity::Counts c = model_.counts();
		std::fprintf(stderr, "[test] activity: counts needs_you=%d error=%d stuck=%d working=%d queued=%d unread=%d idle=%d open=%d pill=\"%s\" badge=\"%s\"\n",
			c.needs_you, c.error, c.stuck, c.working, c.queued, c.unread, c.idle, c.open, activity::pill_text(c).c_str(), badge_.c_str());
		size_t n = 0;
		for (const Item* i : model_.sorted()) std::fprintf(stderr, "[test] activity: %zu %s\n", n++, activity::describe(*i).c_str());
		for (const auto& [ws, wc] : model_.counts_by_workspace())
			std::fprintf(stderr, "[test] activity: workspace %s needs_you=%d working=%d stuck=%d open=%d\n", ws.empty() ? "-" : ws.c_str(), wc.needs_you, wc.working,
				wc.stuck, wc.open);
	} else if (what == "open") {
		open_modal();
		std::fprintf(stderr, "[test] activity: modal open=%d\n", modal_open() ? 1 : 0);
	} else if (what == "rows") {
		if (modal_) modal_->test("dump");
	} else if (what == "close") {
		if (modal_) modal_->close();
	} else if (what == "pill") {
		std::fprintf(stderr, "[test] activity: pill \"%s\"\n", pill_.c_str());
	} else if (what.starts_with("act:")) {
		// act:<n>:<action>, n in the modal's order (every row, needs-you first)
		const std::string rest = what.substr(4);
		const size_t colon = rest.find(':');
		const size_t index = static_cast<size_t>(std::atoi(rest.substr(0, colon).c_str()));
		const std::string action = colon == std::string::npos ? std::string("open") : rest.substr(colon + 1);
		const std::vector<const Item*> rows = model_.sorted();
		if (index >= rows.size()) {
			std::fprintf(stderr, "[test] activity: act: no row %zu (%zu rows)\n", index, rows.size());
			return;
		}
		const std::string id = rows[index]->id;
		const bool ok = act(id, action);
		std::fprintf(stderr, "[test] activity: act %zu:%s -> %s\n", index, action.c_str(), ok ? "ok" : "no");
	} else if (modal_) {
		modal_->test(what);
	}
}

} // namespace ed
