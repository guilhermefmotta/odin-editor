#include "workspace/conflict_resolver.hpp"

#include "app/editor_app.hpp"
#include "core/config.hpp"
#include "core/files.hpp"
#include "core/process.hpp"
#include "core/raven.hpp"
#include "core/toast.hpp"
#include "editor/document_manager.hpp"
#include "engine/engine.hpp"
#include "session/agent_session.hpp"
#include "session/agent_view.hpp"
#include "session/session_model.hpp"
#include "session/sessions.hpp"
#include "team/team.hpp"
#include "workspace/change_ledger.hpp"
#include "workspace/claims_center.hpp"
#include "workspace/conflict_auto.hpp"
#include "workspace/review_model.hpp"
#include "workspace/workspace.hpp"
#include "workspace/workspace_changes.hpp"
#include "workspace/workspace_review.hpp"
#include "workspace/workspace_list.hpp"
#include "workspace/workspace_roots.hpp"
#include "workspace/workspaces_panel.hpp"

#include <chrono>
#include <cstdio>
#include <ctime>
#include <format>

namespace ed {

namespace {

int64_t now_ms() {
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

constexpr int64_t kWaitMaxMs = 120000; // a writer still holding the file: waited at most this long
constexpr int kMaxTries = 3;            // the file changed under a merge: merged again at most so many times

std::string key_of(const std::string& ws, const std::string& path) { return ws + '\n' + path; }

} // namespace

struct ConflictResolver::Impl {
	ConflictResolver& self;
	EditorApp& app;
	explicit Impl(ConflictResolver& s, EditorApp& a) : self(s), app(a) {}

	enum class Phase { Waiting, Resolving, Failed, Done };
	struct Job {
		std::string ws, path, rel;
		int64_t conflict_at = 0, since = 0, started = 0;
		Phase phase = Phase::Waiting;
		int tries = 0;
		std::string a_session, b_session, a_ws, label_a, label_b;
		std::string resolver, resolver_bot, resolver_name;
		bool via_view = false;
		std::string base, a, b;
		std::string given; // the file the resolver was given (B with every non-conflicting change of both)
		wsauto::Plan plan;
		std::string note; // why it failed (shown) / what was done
	};
	std::map<std::string, Job> jobs;
	std::map<std::string, std::string> attempts; // ws\npath -> a failed resolver's attempt
	Timer tick_timer, scan_timer;
	std::shared_ptr<bool> alive = std::make_shared<bool>(true);

	void notify() {
		for (const auto& fn : self.listeners_) fn();
	}

	std::string bot_name(const std::string& session, const std::string& bot) const {
		const session::SessionRecord* r = app.sessions().find_record(session);
		const std::string agent = !bot.empty() ? bot : r ? r->agent : std::string();
		if (const team::Teammate* t = app.team().find(agent.empty() ? std::string("maestro") : agent); t && !t->name.empty()) return t->name;
		if (!agent.empty()) return agent;
		return r ? std::string("Maestro") : std::string("a bot");
	}

	std::string intent_of(const std::string& session) const {
		const session::SessionRecord* r = app.sessions().find_record(session);
		if (!r) return {};
		std::string s = r->title;
		if (!r->prompt.empty() && r->prompt != r->title) s += (s.empty() ? "" : " \xE2\x80\x94 ") + r->prompt.substr(0, 600);
		return s;
	}

	std::vector<std::string> roots_of(const std::string& ws) const {
		std::vector<std::string> roots;
		if (const wslist::Entry* we = app.workspaces().ready() ? app.workspaces().list().find(ws) : nullptr) roots = we->roots;
		if (roots.empty())
			for (const WorkspaceRoot& r : app.workspace().roots().list()) roots.push_back(files::generic(r.path));
		return roots;
	}

	// ---- finding work ----

	void scan() {
		if (!self.automatic() || !app.workspaces().ready()) return;
		bool any = false;
		for (const WorkspaceChanges::Conflict& c : app.workspace_changes().conflicts()) {
			const std::string k = key_of(c.workspace, c.path);
			auto it = jobs.find(k);
			if (it != jobs.end() && it->second.conflict_at == c.since) continue; // known (failed ones stay the user's)
			Job j;
			j.ws = c.workspace;
			j.path = c.path;
			j.conflict_at = c.since;
			j.since = now_ms();
			j.rel = wsreview::place_of(c.path, roots_of(c.workspace)).rel;
			jobs[k] = std::move(j);
			any = true;
			std::fprintf(stderr, "[test] autoconflict: queued %s\n", c.path.c_str());
		}
		if (any) {
			notify();
			if (!tick_timer.active()) tick_timer.start(0.5, true, [this] { tick(); });
			tick();
		}
	}

	// a writer still edits the file (its claim held, its turn not over)
	bool writer_busy(const Job& j) {
		const wsledger::Entry* e = app.workspace_changes().fresh_ledger(j.ws).find(j.path);
		if (!e) return false;
		for (const claims::Claim& c : app.claims().others_on(j.path, std::string()))
			if (wsledger::written_by(*e, c.session) || c.session == e->conflict_with) return true;
		return false;
	}

	void tick() {
		bool pending = false;
		const int64_t now = now_ms();
		std::vector<std::string> ready;
		for (auto& [k, j] : jobs) {
			if (j.phase == Phase::Waiting) {
				pending = true;
				if (writer_busy(j) && now - j.since < kWaitMaxMs) continue;
				ready.push_back(k);
			} else if (j.phase == Phase::Resolving) {
				pending = true;
				const int timeout = std::max(10, app.config().agents_conflict_timeout);
				if (now - j.started > static_cast<int64_t>(timeout) * 1000) {
					std::fprintf(stderr, "[test] autoconflict: resolver timed out on %s\n", j.path.c_str());
					resolver_done(k, true, "it took longer than " + std::to_string(timeout) + " s");
				}
			}
		}
		for (const std::string& k : ready) run(k);
		if (!pending) tick_timer.cancel();
	}

	// ---- the merge ----

	void fail(Job& j, const std::string& why) {
		j.phase = Phase::Failed;
		j.note = why;
		std::fprintf(stderr, "[test] autoconflict: needs you on %s (%s)\n", j.path.c_str(), why.c_str());
		app.status("Odin could not merge {} by itself ({}): Compare Writers is ready.", j.rel, why);
		notify();
	}

	void run(const std::string& k) {
		auto it = jobs.find(k);
		if (it == jobs.end()) return;
		Job& j = it->second;
		WorkspaceChanges& changes = app.workspace_changes();
		const wsledger::Entry* found = changes.fresh_ledger(j.ws).find(j.path);
		if (!found || !wsledger::open_conflict(*found)) { // resolved meanwhile (by the user, another window)
			jobs.erase(it);
			notify();
			return;
		}
		const wsledger::Entry e = *found;
		const std::optional<wsledger::Writer> b = wsledger::latest_writer(e);
		if (!b) return fail(j, "no writer known");
		// A: the one it overlapped with (this ledger's writer, else the other workspace's: read only)
		std::optional<wsledger::Writer> a;
		std::string a_ws;
		for (const wsledger::Writer& w : e.writers)
			if (w.session == e.conflict_with && w.session != b->session && !w.after.empty()) a = w;
		if (!a && !e.conflict_workspace.empty())
			if (const wsledger::Entry* o = changes.fresh_ledger(e.conflict_workspace).find(j.path)) {
				for (const wsledger::Writer& w : o->writers)
					if (w.session == e.conflict_with && !w.after.empty()) a = w;
				if (a) a_ws = e.conflict_workspace;
			}
		if (!a)
			if (const auto pair = wsledger::conflict_pair(e)) a = pair->first;
		if (!a) return fail(j, "the other bot's write was not kept");
		std::optional<std::string> base;
		if (e.base == wsledger::Base::Blob) base = changes.baseline(j.ws, e.blob);
		else if (e.base == wsledger::Base::Absent) base = std::string();
		const std::optional<std::string> a_text = changes.baseline(a_ws.empty() ? j.ws : a_ws, a->after);
		const std::optional<std::string> b_text = wsfiles::read_small(fs::path(j.path));
		if (!base || !a_text || !b_text) return fail(j, "its baseline or a writer's snapshot is not kept (too big or binary)");
		std::optional<std::string> b_before;
		if (!b->before.empty()) b_before = changes.baseline(j.ws, b->before);
		j.a_session = a->session;
		j.b_session = b->session;
		j.a_ws = a_ws;
		j.label_a = bot_name(a->session, a->bot);
		j.label_b = bot_name(b->session, b->bot);
		j.base = *base;
		j.a = *a_text;
		j.b = *b_text;
		j.plan = wsauto::decide(j.base, j.a, j.b, b_before);
		std::fprintf(stderr, "[test] autoconflict: %s %s (%s)\n", j.rel.c_str(),
			j.plan.outcome == wsauto::Outcome::AlreadyMerged ? "already-merged" : j.plan.outcome == wsauto::Outcome::Clean ? "clean" : "conflict",
			j.plan.why.c_str());
		if (j.plan.outcome == wsauto::Outcome::Conflict) return start_resolver(k);
		if (j.plan.outcome == wsauto::Outcome::Clean) {
			// never over a file that moved since the merge read it: merged again from what is there
			const std::optional<std::string> now = wsfiles::read_small(fs::path(j.path));
			if (!now || *now != j.b) {
				if (++j.tries >= kMaxTries) return fail(j, "the file kept changing");
				std::fprintf(stderr, "[test] autoconflict: %s changed under the merge, again\n", j.rel.c_str());
				return run(k);
			}
			if (!changes.write_file(j.ws, j.path, j.plan.result)) return fail(j, "the file could not be written");
			app.docs().reload_changed();
		}
		finish(j, "auto", "auto", j.plan.outcome == wsauto::Outcome::Clean ? j.plan.result : j.b,
			std::format("auto-merged ({}): A {}, B {}", j.plan.why, j.label_a, j.label_b));
		jobs.erase(k);
		notify();
	}

	// the merge recorded in this workspace's ledger: both writers kept, the entry unreviewed
	void finish(Job& j, const std::string& by, const std::string& bot, const std::string& result, const std::string& summary) {
		WorkspaceChanges& changes = app.workspace_changes();
		wsledger::Merge m;
		m.by = by;
		m.a = j.a_session;
		m.a_workspace = j.a_ws;
		m.b = j.b_session;
		m.before = changes.put_blob(j.ws, j.b);
		m.result = changes.put_blob(j.ws, result);
		changes.set_merge(j.ws, j.path, m, summary);
		attempts.erase(key_of(j.ws, j.path));
		const std::string file = fs::path(j.path).filename().string();
		const std::string line = by == "auto" ? wsauto::merged_line(j.label_a, j.label_b, file)
			: std::format("{} merged the changes of {} and {} in {}", j.resolver_name, j.label_a, j.label_b, file);
		Done d{ j.ws, j.path, line, bot == "auto" ? std::string() : bot, static_cast<int64_t>(std::time(nullptr)) };
		std::erase_if(self.recent_, [&](const Done& x) { return x.workspace == d.workspace && x.path == d.path; });
		self.recent_.insert(self.recent_.begin(), d);
		if (self.recent_.size() > 20) self.recent_.resize(20);
		std::fprintf(stderr, "[test] autoconflict: merged %s by %s: %s\n", j.rel.c_str(), by.c_str(), summary.c_str());
		const std::string ws = j.ws, path = j.path;
		app.toast().show(Toast::Kind::Info, line + " \xC2\xB7 ready for your review", "Review", [this, ws, path] {
			if (app.workspaces().active_id() != ws) app.workspaces().activate(ws);
			app.workspace_changes().review().open();
		}, 8.0);
	}

	// ---- the resolver bot ----

	void start_resolver(const std::string& k) {
		Job& j = jobs[k];
		// the file first gets every change of both that does not conflict (the conflicting parts as B wrote
		// them): the bot merges those parts only; re-checked first (never over a newer write)
		{
			const std::optional<std::string> now = wsfiles::read_small(fs::path(j.path));
			if (!now || *now != j.b) {
				if (++j.tries >= kMaxTries) return fail(j, "the file kept changing");
				return run(k);
			}
			j.given = j.plan.compare.result();
			if (j.given != j.b && !app.workspace_changes().write_file(j.ws, j.path, j.given)) return fail(j, "the file could not be written");
			app.docs().reload_changed();
		}
		const wsauto::Side a{ j.label_a, intent_of(j.a_session), j.a }, b{ j.label_b, intent_of(j.b_session), j.b };
		const std::string text = wsauto::prompt(j.plan, j.path, j.rel, a, b);
		Sessions& sessions = app.sessions();
		// the workspace's Maestro session when it runs and is free
		for (session::AgentView* v : sessions.open_views()) {
			if (!v || !v->valid() || v->busy()) continue;
			const session::SessionRecord* r = sessions.find_record(v->key());
			if (!r || r->agent != "maestro" || sessions.workspace_of_session(v->key()) != j.ws) continue;
			if (!v->deliver(text)) continue;
			j.resolver = v->key();
			j.resolver_bot = "maestro";
			j.via_view = true;
			break;
		}
		if (j.resolver.empty()) {
			Sessions::Background how;
			how.title = "\xE2\x9A\x99 Resolve conflict \xC2\xB7 " + fs::path(j.path).filename().string();
			how.agent = app.config().agents_conflict_bot.empty() ? std::string("maestro") : app.config().agents_conflict_bot;
			how.mode = "acceptEdits"; // it edits that one file; never bypass
			how.origin = "conflict";
			how.workspace = j.ws;
			std::string cwd = wsreview::place_of(j.path, roots_of(j.ws)).root;
			if (cwd.empty()) cwd = files::generic(fs::path(j.path).parent_path());
			std::weak_ptr<bool> weak = alive;
			j.resolver_bot = how.agent;
			j.resolver = sessions.start_background(fs::path(cwd), text, how, [this, weak, k](const std::string&, const std::string&, bool failed) {
				const auto l = weak.lock();
				if (!l || !*l) return;
				post_ui([this, weak, k, failed] {
					if (const auto l2 = weak.lock(); l2 && *l2) resolver_done(k, failed, failed ? "its turn failed" : "");
				});
			});
		}
		if (j.resolver.empty()) return fail(j, "no bot could be started to resolve it");
		j.resolver_name = bot_name(j.resolver, j.resolver_bot);
		j.phase = Phase::Resolving;
		j.started = now_ms();
		std::fprintf(stderr, "[test] autoconflict: resolving %s with %s (%s)\n", j.rel.c_str(), j.resolver_name.c_str(), j.resolver.c_str());
		app.status("Resolving the conflict in {} with {}\xE2\x80\xA6", j.rel, j.resolver_name);
		notify();
	}

	// a resolver session's turn ended (any engine)
	void on_event(const session::AgentSession& s, const engine::Event& e) {
		const bool end = e.kind == engine::Event::Kind::TurnResult || e.kind == engine::Event::Kind::Exited ||
			(e.kind == engine::Event::Kind::Line && e.json["type"].as_string() == "result");
		if (!end) return;
		for (auto& [k, j] : jobs) {
			if (j.phase != Phase::Resolving || !j.via_view || j.resolver != s.key()) continue;
			const std::string key = k;
			const bool exited = e.kind == engine::Event::Kind::Exited;
			std::weak_ptr<bool> weak = alive;
			// after the ledger saw its last edit (the same events)
			post_ui([this, weak, key, exited] {
				if (const auto l = weak.lock(); l && *l) resolver_done(key, exited, exited ? "its session ended" : "");
			});
			return;
		}
	}

	void resolver_done(const std::string& k, bool failed, const std::string& why) {
		auto it = jobs.find(k);
		if (it == jobs.end() || it->second.phase != Phase::Resolving) return;
		Job& j = it->second;
		WorkspaceChanges& changes = app.workspace_changes();
		const std::optional<std::string> now = wsfiles::read_small(fs::path(j.path));
		// another writer (not the resolver) wrote it meanwhile: its work is not the resolver's to judge
		bool other = false;
		if (const wsledger::Entry* e = changes.fresh_ledger(j.ws).find(j.path))
			for (const wsledger::Writer& w : e->writers) other |= w.session != j.resolver && w.last > j.started;
		wsauto::Verdict v;
		if (!now) v = { false, "the file is gone" };
		else if (other) v = { false, "another bot wrote it meanwhile" };
		else if (failed) v = { false, why.empty() ? std::string("its turn failed") : why };
		else v = wsauto::verify(j.plan, j.given, *now);
		std::fprintf(stderr, "[test] autoconflict: verify %s: %s (%s)\n", j.rel.c_str(), v.ok ? "ok" : "rejected", v.why.c_str());
		if (v.ok) {
			finish(j, "bot:" + j.resolver_name, j.resolver_bot, *now, std::format("resolved by {}: {}; A {}, B {}", j.resolver_name, v.why, j.label_a, j.label_b));
			jobs.erase(it);
			notify();
			return;
		}
		// the attempt kept for Compare Writers, the file put back as B left it (never over a later write)
		if (now && *now != j.b && !other) {
			attempts[key_of(j.ws, j.path)] = *now;
			changes.write_file(j.ws, j.path, j.b);
			changes.drop_writer(j.ws, j.path, j.resolver);
			app.docs().reload_changed();
		}
		fail(j, std::format("{}'s merge was not accepted: {}", j.resolver_name, v.why));
	}

	// ---- worktrees ----

	struct WtFile {
		std::string rel, base, a, b;
		bool ok = false;
	};
};

ConflictResolver::ConflictResolver(EditorApp& app) : impl_(std::make_unique<Impl>(*this, app)) {}
ConflictResolver::~ConflictResolver() { *impl_->alive = false; }

ConflictResolver& ConflictResolver::of(EditorApp& app) {
	static ConflictResolver* r = new ConflictResolver(app); // lives as long as the app
	return *r;
}

void ConflictResolver::init() {
	Impl& m = *impl_;
	std::weak_ptr<bool> weak = m.alive;
	m.app.workspace_changes().on_changed([&m, weak] {
		if (const auto l = weak.lock(); !l || !*l) return;
		m.scan_timer.start(0.2, false, [&m] { m.scan(); });
	});
	session::AgentSession::add_event_listener([&m, weak](const session::AgentSession& s, const engine::Event& e) {
		if (const auto l = weak.lock(); l && *l) m.on_event(s, e);
	});
}

bool ConflictResolver::automatic() const { return impl_->app.config().agents_conflicts != "ask"; }

std::optional<ConflictResolver::Status> ConflictResolver::status(const std::string& workspace, const std::string& path) const {
	const auto it = impl_->jobs.find(key_of(workspace, path));
	if (it == impl_->jobs.end()) return std::nullopt;
	const Impl::Job& j = it->second;
	const std::string file = fs::path(path).filename().string();
	switch (j.phase) {
	case Impl::Phase::Waiting:
		return Status{ "waiting", std::format("Merging the changes to {} once both bots are done with it\xE2\x80\xA6", file), {} };
	case Impl::Phase::Resolving:
		return Status{ "resolving", std::format("Resolving conflict in {} with {}\xE2\x80\xA6", file, j.resolver_name), j.resolver_bot };
	default: return std::nullopt;
	}
}

void ConflictResolver::dismiss(const std::string& workspace, const std::string& path) {
	std::erase_if(recent_, [&](const Done& d) { return d.workspace == workspace && d.path == path; });
	impl_->notify();
}

std::optional<std::string> ConflictResolver::attempt(const std::string& workspace, const std::string& path) const {
	const auto it = impl_->attempts.find(key_of(workspace, path));
	if (it == impl_->attempts.end()) return std::nullopt;
	return it->second;
}

bool ConflictResolver::undo(const std::string& workspace, const std::string& path) {
	Impl& m = *impl_;
	WorkspaceChanges& changes = m.app.workspace_changes();
	const wsledger::Entry* e = changes.fresh_ledger(workspace).find(path);
	if (!e || e->merge.by.empty()) {
		m.app.status("{} was not merged by Odin: nothing to undo.", fs::path(path).filename().string());
		return false;
	}
	const wsledger::Merge merge = e->merge;
	const std::optional<std::string> before = changes.baseline(workspace, merge.before), result = changes.baseline(workspace, merge.result);
	const std::optional<std::string> now = wsfiles::read_small(fs::path(path));
	if (!before || !result || !now || *now != *result) {
		m.app.status("{} changed since it was merged: not undone (nothing is lost: both writers' copies are kept).", fs::path(path).filename().string());
		std::fprintf(stderr, "[test] autoconflict: undo refused (file changed)\n");
		return false;
	}
	if (*now != *before && !changes.write_file(workspace, path, *before)) return false;
	m.app.docs().reload_changed();
	changes.undo_merge(workspace, path);
	// the conflict is the user's again (not merged by itself a second time)
	if (const wsledger::Entry* again = changes.fresh_ledger(workspace).find(path)) {
		Impl::Job j;
		j.ws = workspace;
		j.path = path;
		j.conflict_at = again->conflict_at;
		j.phase = Impl::Phase::Failed;
		j.note = "merge undone";
		m.jobs[key_of(workspace, path)] = std::move(j);
	}
	dismiss(workspace, path);
	std::fprintf(stderr, "[test] autoconflict: undone %s\n", path.c_str());
	m.app.status("Merge undone: {} is as {} left it; the conflict is yours in Compare Writers.", fs::path(path).filename().string(),
		m.bot_name(merge.b, {}));
	return true;
}

void ConflictResolver::worktree_refused(const std::string& name, const std::string& repo, const std::string& worktree, const std::string& base,
	const std::vector<std::string>& list, std::function<void(bool, const std::string&)> done) {
	Impl& m = *impl_;
	if (!automatic() || list.empty()) {
		done(false, "");
		return;
	}
	std::weak_ptr<bool> weak = m.alive;
	run_async([&m, weak, name, repo, worktree, base, list, done] {
		std::vector<Impl::WtFile> out;
		std::string why;
		const ProcessResult top = Process::run({ "git", "-C", worktree, "rev-parse", "--show-toplevel" }, fs::path(worktree));
		std::string wt_top = top.out;
		while (!wt_top.empty() && (wt_top.back() == '\n' || wt_top.back() == '\r')) wt_top.pop_back();
		if (top.exit_code != 0 || wt_top.empty()) why = "its worktree is gone";
		for (const std::string& rel : list) {
			if (!why.empty()) break;
			Impl::WtFile f;
			f.rel = rel;
			const ProcessResult show = Process::run({ "git", "-C", wt_top, "show", base + ":" + rel }, fs::path(wt_top));
			const std::optional<std::string> a = wsfiles::read_small(fs::path(wt_top) / rel), b = wsfiles::read_small(fs::path(repo) / rel);
			if (!a || !b || show.exit_code != 0) {
				why = rel + " was added or deleted on one side";
				break;
			}
			f.base = show.out;
			f.a = *a;
			f.b = *b;
			out.push_back(std::move(f));
		}
		post_ui([&m, weak, name, repo, out, why, done]() mutable {
			if (const auto l = weak.lock(); !l || !*l) return;
			if (!why.empty()) {
				std::fprintf(stderr, "[test] autoconflict: worktree %s not merged (%s)\n", name.c_str(), why.c_str());
				done(false, why);
				return;
			}
			std::vector<std::string> results;
			int conflicts = 0;
			for (const Impl::WtFile& f : out) {
				const wsauto::Plan p = wsauto::decide(f.base, f.a, f.b);
				if (p.outcome == wsauto::Outcome::Conflict) {
					++conflicts;
					std::fprintf(stderr, "[test] autoconflict: worktree %s: %s in conflict\n", name.c_str(), f.rel.c_str());
				}
				results.push_back(p.result);
			}
			if (conflicts > 0) {
				done(false, std::format("{} file{} changed in the same lines in your folder and the worktree", conflicts, conflicts == 1 ? "" : "s"));
				return;
			}
			// every file merges: re-checked, then written through this workspace's ledger
			WorkspaceChanges& changes = m.app.workspace_changes();
			const std::string ws = m.app.workspaces().active_id();
			for (size_t i = 0; i < out.size(); ++i) {
				const std::string path = files::generic(fs::path(repo) / out[i].rel);
				const std::optional<std::string> now = wsfiles::read_small(fs::path(path));
				if (!now || *now != out[i].b) {
					done(false, out[i].rel + " changed meanwhile");
					return;
				}
			}
			for (size_t i = 0; i < out.size(); ++i) {
				const std::string path = files::generic(fs::path(repo) / out[i].rel);
				if (results[i] != out[i].b) changes.write_file(ws, path, results[i]);
			}
			m.app.docs().reload_changed();
			std::fprintf(stderr, "[test] autoconflict: worktree %s merged %zu file(s)\n", name.c_str(), out.size());
			done(true, std::format("merged with your folder's changes ({} file{}, no line in conflict)", out.size(), out.size() == 1 ? "" : "s"));
		});
	});
}

void ConflictResolver::test(const std::string& what) {
	Impl& m = *impl_;
	if (what == "dump") {
		static const char* const kPhase[] = { "waiting", "resolving", "failed", "done" };
		std::fprintf(stderr, "[test] autoconflict: mode=%s jobs=%zu recent=%zu\n", automatic() ? "auto" : "ask", m.jobs.size(), recent_.size());
		for (const auto& [k, j] : m.jobs)
			std::fprintf(stderr, "[test] autoconflict:   %s %s %s\n", kPhase[static_cast<int>(j.phase)], j.path.c_str(), j.note.c_str());
		for (const Done& d : recent_) std::fprintf(stderr, "[test] autoconflict:   done %s: %s\n", d.path.c_str(), d.text.c_str());
	} else if (what.starts_with("undo:")) {
		const std::string path = what.substr(5);
		undo(m.app.workspaces().active_id(), files::generic(fs::path(path)));
	} else if (what == "scan") {
		m.scan();
	}
}

} // namespace ed
