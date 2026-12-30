// "Run in parallel" (docs/plans/multitasking.md B4, session/fork): a message typed while a chat works
// starts NOW as a fork of that chat. It is a delegation of the chat to the chat's own bot, engine and
// model (Claude Code, Codex and the other ACP agents alike: the editor carries the context, not the
// engine), so it has what a direct @bot run has: its live card in the chat and its report there (Open,
// Stop, Send to Review, Merge into this chat), the orchestrator's queue with the per-folder limit's reason,
// the file claims (a bot's run: held under "auto"), the Activity (kind "parallel"). The chat's next turn
// is told how it ended (AgentSession's notes: never mid-turn).
#include "flow/flow_center.hpp"

#include "app/editor_app.hpp"
#include "core/files.hpp"
#include "engine/engine.hpp"
#include "session/agent_view.hpp"
#include "session/fork.hpp"
#include "session/sessions.hpp"
#include "team/team.hpp"
#include "team/workflow.hpp"

#include <algorithm>
#include <cstdlib>
#include <format>
#include <string>
#include <vector>

namespace ed {

namespace {

flow::Vocabulary fork_vocab(const Team& team, bool& user) {
	flow::Vocabulary v;
	user = false;
	if (const team::WorkflowProfile* p = team.workflow(); p && p->has_orchestrator) {
		if (!p->vocab.ok.empty() || !p->vocab.warn.empty() || !p->vocab.error.empty()) {
			if (!p->vocab.ok.empty()) v.ok = p->vocab.ok;
			if (!p->vocab.warn.empty()) v.warn = p->vocab.warn;
			if (!p->vocab.error.empty()) v.error = p->vocab.error;
			user = true;
		}
	}
	return v;
}

} // namespace

std::string FlowCenter::fork(const ForkSend& send, std::string& error) {
	if (!orch_ || send.session.empty()) {
		error = "no chat to fork";
		return {};
	}
	session::AgentView* chat = app_.sessions().session_view(send.session);
	if (!chat) {
		error = "the chat is not open";
		return {};
	}
	// copied: starting the fork adds a record (the records move, a pointer would dangle)
	std::string engine_id = chat->session().engine_id(), model;
	if (const session::SessionRecord* rec = app_.sessions().find_record(send.session)) model = rec->model;
	if (engine_id.empty()) engine_id = engine::Registry::get().default_id();
	std::string bot = chat->session().agent();
	if (bot.empty()) bot = "maestro";
	std::string cwd = files::generic(app_.sessions().session_folder(send.session));
	if (cwd.empty()) cwd = files::generic(chat->session().cwd());
	if (cwd.empty()) {
		error = "the chat has no folder";
		return {};
	}
	flow::DelegateArgs a;
	a.caller = send.session;
	a.teammate = bot;
	a.teammate_name = app_.team().who(bot).name;
	// the chat's engine and model (the bot's own settings are for its delegations, not a copy of this chat)
	a.engine = engine_id;
	a.model = model;
	a.engine_name = engine::Registry::get().short_name(engine_id);
	a.task = send.task;
	a.context = send.context;
	a.files = send.files;
	a.cwd = cwd;
	a.caller_name = "The user";
	a.direct = true;
	a.fork = true;
	a.isolate = send.isolate && can_isolate(cwd);
	a.mode = chat->session().permission_mode();
	a.vocab = fork_vocab(app_.team(), a.user_vocab);
	a.rules = flow::project_rules(fs::path(cwd), a.engine, a.rules_source);
	const std::string id = orch_->delegate(std::move(a), error);
	if (id.empty()) return {};
	fork_runs_[id] = { send.session, send.task };
	if (orch_->delegation(id) && orch_->delegation(id)->args.isolate) watch_worktree(id);
	// the chat's model hears of it before its next message (replaced by how it ended)
	chat->session().set_note(id, session::fork_note(send.task, "running", {}, {}));
	std::weak_ptr<bool> alive = alive_;
	orch_->when_done(id, [this, alive, id](const flow::Delegation& d) {
		if (const auto a2 = alive.lock(); a2 && *a2) fork_done(id, d);
	});
	app_.sessions().activity_changed();
	return id;
}

void FlowCenter::fork_done(const std::string& id, const flow::Delegation& d) {
	const auto it = fork_runs_.find(id);
	if (it == fork_runs_.end()) return;
	const ForkRun run = it->second; // kept (Merge into this chat reads the task)
	session::AgentView* chat = app_.sessions().session_view(run.caller);
	if (!chat) return;
	const char* state = d.outcome.state == flow::NodeState::Done ? "done" : d.outcome.state == flow::NodeState::Stopped ? "stopped" : "failed";
	const flow::FriendlyReport f = flow::friendly_report(d.outcome.report);
	std::string summary = f.body.empty() ? d.outcome.report : f.body;
	if (summary.empty()) summary = d.outcome.note;
	const std::string note = session::fork_note(run.task, state, summary, d.outcome.files);
	// not told yet that it started: told how it ended instead; told already: its end follows
	chat->session().set_note(chat->session().note_pending(id) ? id : id + ".end", note);
	// its siblings still at work hear of it now, mid-turn: none of the chat's runs is left blind
	const std::string news = session::fork_sibling_note(run.task, state, summary, d.outcome.files);
	for (auto& [other, sib] : fork_runs_) {
		if (other == id || sib.caller != run.caller) continue;
		const flow::Delegation* od = orch_->delegation(other);
		if (!od || od->done) continue;
		sib.news.push_back(news);
		fork_tell(other);
	}
	// its report in the chat: Merge into this chat (its answer quoted in the composer), Send to Review
	if (d.outcome.state == flow::NodeState::Done) {
		session::Conversation& conv = chat->session().conversation();
		for (size_t i = 0; i < conv.size(); ++i) {
			session::Block& b = conv.block(i);
			if (b.kind != session::Block::Kind::Text || b.tool_id != "report-dlg-" + id) continue;
			const std::string tail = "\n\n[Merge into this chat](odin-review:merge:" + id + ") \xC2\xB7 [Send to Review](odin-review:" + id + ")";
			b.text += tail;
			if (!b.expanded.empty()) b.expanded += tail;
			++b.revision;
		}
		if (chat->session().on_changed) chat->session().on_changed();
	}
	chat->save_history();
	app_.sessions().activity_changed();
}

std::string FlowCenter::fork_session(const std::string& id) {
	const flow::Delegation* d = orch_ ? orch_->delegation(id) : nullptr;
	if (!d) return {};
	if (!d->callee.empty()) return d->callee;
	// launched after a wait for a place: its node knows the session
	const flow::Graph* g = orch_->graph(d->session);
	const flow::Node* n = g ? g->node(d->node_id) : nullptr;
	return n ? n->session : std::string();
}

void FlowCenter::fork_tell(const std::string& id) {
	const auto it = fork_runs_.find(id);
	if (it == fork_runs_.end() || it->second.news.empty()) return;
	const flow::Delegation* d = orch_ ? orch_->delegation(id) : nullptr;
	if (!d || d->done) {
		it->second.news.clear();
		return;
	}
	const std::string key = fork_session(id);
	session::AgentView* v = key.empty() ? nullptr : app_.sessions().session_view(key);
	if (!v) return; // not up yet: told when it is
	session::AgentSession& s = v->session();
	for (const std::string& text : it->second.news) {
		// its turn at work reads it at its next step; an engine with no mid-turn input (or no turn yet): before its next message
		if (!s.steer(text)) s.set_note("fork-news-" + std::to_string(++fork_news_seq_), text);
	}
	it->second.news.clear();
	if (s.on_changed) s.on_changed();
}

void FlowCenter::fork_tell_all() {
	for (auto& [id, run] : fork_runs_)
		if (!run.news.empty()) fork_tell(id);
}

std::string FlowCenter::fork_answer(const std::string& id, std::string* task) const {
	const auto it = fork_runs_.find(id);
	const flow::Delegation* d = orch_ ? orch_->delegation(id) : nullptr;
	if (it == fork_runs_.end() || !d || !d->done) return {};
	if (task) *task = it->second.task;
	const flow::FriendlyReport f = flow::friendly_report(d->outcome.report);
	return f.body.empty() ? d->outcome.report : f.body;
}

std::vector<session::ForkInfo::Sibling> FlowCenter::fork_siblings(const std::string& session) const {
	std::vector<std::pair<std::string, session::ForkInfo::Sibling>> runs; // by id: started in order
	for (const auto& [id, run] : fork_runs_) {
		if (run.caller != session) continue;
		session::ForkInfo::Sibling s;
		s.task = run.task;
		s.state = "running";
		if (const flow::Delegation* d = orch_ ? orch_->delegation(id) : nullptr; d && d->done) {
			s.state = d->outcome.state == flow::NodeState::Done ? "done" : d->outcome.state == flow::NodeState::Stopped ? "stopped" : "failed";
			const flow::FriendlyReport f = flow::friendly_report(d->outcome.report);
			s.answer = f.body.empty() ? d->outcome.report : f.body;
			if (s.answer.empty()) s.answer = d->outcome.note;
		}
		runs.emplace_back(id, std::move(s));
	}
	// ids "d<n>": started in the order of n (the map's order puts d10 before d9)
	auto num = [](const std::string& id) { return std::strtoull(id.c_str() + (id.empty() ? 0 : 1), nullptr, 10); };
	std::stable_sort(runs.begin(), runs.end(), [&](const auto& a, const auto& b) { return num(a.first) < num(b.first); });
	std::vector<session::ForkInfo::Sibling> out;
	for (auto& r : runs) out.push_back(std::move(r.second));
	return out;
}

} // namespace ed
