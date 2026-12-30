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

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <format>
#include <set>
#include <system_error>

namespace ed {

namespace {

int64_t now_ms() {
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

constexpr int64_t kWaitMaxMs = 120000; // a writer still holding the file: waited at most this long
constexpr int kMaxTries = 3;            // the file changed under a merge: merged again at most so many times
constexpr int kMaxReruns = 3;           // another bot wrote it while a resolver merged it: merged again at most so many times

std::string key_of(const std::string& ws, const std::string& path) { return ws + '\n' + path; }
std::string wt_key(const std::string& name, const std::string& rel) { return "wt\n" + name + '\n' + rel; }

// where a worktree's conflicting file is merged (never in the folder until every file of the run is)
fs::path scratch_dir(const std::string& name) { return files::config_dir() / "worktrees" / (name + ".merge"); }

const char* ordinal(int n) {
	switch (n) {
	case 1: return "1st";
	case 2: return "2nd";
	case 3: return "3rd";
	default: return "next";
	}
}

} // namespace

struct ConflictResolver::Impl {
	ConflictResolver& self;
	EditorApp& app;
	explicit Impl(ConflictResolver& s, EditorApp& a) : self(s), app(a) {}

	enum class Phase { Waiting, Resolving, Failed, Done };
	struct Job {
		std::string ws, path, rel;
		// a worktree's file (its Apply refused by git): `path` its scratch copy the resolver writes, `target`
		// the folder's file, `group` the run's name; "" a live conflict (`path` the file itself)
		std::string group, target;
		int64_t conflict_at = 0, since = 0, started = 0;
		Phase phase = Phase::Waiting;
		int tries = 0, reruns = 0, gen = 0;
		bool again = false; // waits to be merged again: another bot wrote the file while it was merged
		std::string a_session, b_session, a_ws, label_a, label_b, intent_a, intent_b;
		std::string resolver, resolver_bot, resolver_name;
		std::set<std::string> resolvers; // every resolver session of its attempts (their writes are not "another bot")
		bool via_view = false;
		std::string base, a, b;
		std::optional<std::string> b_before;
		std::string given; // the file the resolver was given (B with every non-conflicting change of both)
		std::string first_prompt;
		wsauto::Plan plan;
		std::vector<wsauto::Attempt> attempts; // the attempts not accepted
		std::string note; // why it failed (shown) / what was done
	};
	std::map<std::string, Job> jobs;
	std::map<std::string, std::string> attempts; // ws\npath -> a failed resolver's best attempt
	std::map<std::string, std::vector<wsauto::Attempt>> histories; // ws\npath -> the attempts of a conflict now the user's

	// a worktree run whose Apply git refused: its files, merged one by one, written together
	struct WtFile {
		std::string rel, base, a, b, result, by = "auto", bot, b_session, label_b;
		bool conflict = false, resolved = false;
		int attempts = 0;
	};
	struct Group {
		std::string name, repo, worktree, ws, session, bot, label_a;
		std::vector<WtFile> files;
		std::function<void(bool, const std::string&)> done;
		std::function<void(const std::string&)> progress;
		std::function<void(const std::vector<Written>&)> wrote;
		int reruns = 0;
	};
	std::map<std::string, Group> groups;
	std::vector<WorktreeItem> wt_failed; // the worktree files Odin could not merge (the user's now)

	Timer tick_timer, scan_timer, restore_timer;
	bool restored = false;
	std::shared_ptr<bool> alive = std::make_shared<bool>(true);

	void notify() {
		for (const auto& fn : self.listeners_) fn();
	}

	std::string bot_name(const std::string& session, const std::string& bot) const {
		const session::SessionRecord* r = app.sessions().find_record(session);
		const std::string agent = !bot.empty() ? bot : r ? r->agent : std::string();
		const std::string engine = app.sessions().writer_engine(session); // " on Codex": one engine of several
		if (const team::Teammate* t = app.team().find(agent.empty() ? std::string("maestro") : agent); t && !t->name.empty()) return t->name + engine;
		if (!agent.empty()) return agent + engine;
		return r ? "Maestro" + engine : std::string("a bot");
	}

	std::string intent_of(const std::string& session) const {
		const session::SessionRecord* r = app.sessions().find_record(session);
		if (!r) return {};
		// one engine of several: what it was asked last (the session's title is every engine's)
		if (!app.sessions().writer_engine(session).empty())
			if (const session::AgentSession* s = app.sessions().engine_session(session, true))
				if (const std::string asked = s->last_request(); !asked.empty()) return asked.substr(0, 600);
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

	void start_ticking() {
		if (!tick_timer.active()) tick_timer.start(0.5, true, [this] { tick(); });
	}

	// ---- finding work ----

	void scan() {
		if (!restored) restore();
		if (!self.automatic() || !app.workspaces().ready()) return;
		bool any = false;
		for (const WorkspaceChanges::Conflict& c : app.workspace_changes().conflicts()) {
			const std::string k = key_of(c.workspace, c.path);
			auto it = jobs.find(k);
			if (it != jobs.end() && it->second.conflict_at == c.since) continue; // known (failed ones stay the user's)
			// one Odin merges already: a newer overlap (a bot writing it while it is merged) is that merge's to handle
			if (it != jobs.end() && (it->second.phase == Phase::Waiting || it->second.phase == Phase::Resolving)) {
				it->second.conflict_at = c.since;
				continue;
			}
			Job j;
			j.ws = c.workspace;
			j.path = c.path;
			j.conflict_at = c.since;
			j.since = now_ms();
			j.rel = wsreview::place_of(c.path, roots_of(c.workspace)).rel;
			jobs[k] = std::move(j);
			histories.erase(k);
			any = true;
			std::fprintf(stderr, "[test] autoconflict: queued %s\n", c.path.c_str());
		}
		if (any) {
			notify();
			start_ticking();
			tick();
		}
	}

	// a writer still edits the file (its claim held, its turn not over)
	bool writer_busy(const Job& j) {
		const std::string& file = j.group.empty() ? j.path : j.target;
		const wsledger::Entry* e = app.workspace_changes().fresh_ledger(j.ws).find(file);
		if (!e) return false;
		for (const claims::Claim& c : app.claims().others_on(file, std::string())) {
			if (j.resolvers.count(c.session)) continue;
			if (wsledger::written_by(*e, c.session) || c.session == e->conflict_with) return true;
		}
		return false;
	}

	void tick() {
		bool pending = false;
		const int64_t now = now_ms();
		std::vector<std::string> ready;
		std::vector<std::pair<std::string, int>> late;
		for (auto& [k, j] : jobs) {
			if (j.phase == Phase::Waiting) {
				pending = true;
				if (writer_busy(j) && now - j.since < kWaitMaxMs) continue;
				ready.push_back(k);
			} else if (j.phase == Phase::Resolving) {
				pending = true;
				const int timeout = std::max(10, app.config().agents_conflict_timeout);
				if (now - j.started > static_cast<int64_t>(timeout) * 1000) late.emplace_back(k, j.gen);
			}
		}
		for (const auto& [k, gen] : late) {
			const int timeout = std::max(10, app.config().agents_conflict_timeout);
			auto it = jobs.find(k);
			if (it == jobs.end()) continue;
			std::fprintf(stderr, "[test] autoconflict: resolver timed out on %s\n", it->second.rel.c_str());
			stop_resolver(it->second);
			resolver_done(k, gen, true, "it took longer than " + std::to_string(timeout) + " s");
		}
		for (const std::string& k : ready) {
			auto it = jobs.find(k);
			if (it == jobs.end()) continue;
			if (!it->second.group.empty()) wt_ready(k);
			else if (it->second.again) merge_again(k);
			else run(k);
		}
		if (!pending) tick_timer.cancel();
	}

	// ---- the merge ----

	void fail(Job& j, const std::string& why) {
		if (!j.group.empty()) return wt_failed_file(j, why);
		j.phase = Phase::Failed;
		j.note = why;
		if (!j.attempts.empty()) histories[key_of(j.ws, j.path)] = j.attempts;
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
		j.b_before.reset();
		if (!b->before.empty()) j.b_before = changes.baseline(j.ws, b->before);
		j.a_session = a->session;
		j.b_session = b->session;
		j.a_ws = a_ws;
		j.label_a = bot_name(a->session, a->bot);
		j.label_b = bot_name(b->session, b->bot);
		j.intent_a = intent_of(a->session);
		j.intent_b = intent_of(b->session);
		j.base = *base;
		j.a = *a_text;
		j.b = *b_text;
		go(k);
	}

	// another bot wrote the file while it was merged: merged again from what is there now (A and the base
	// as they were; B the file now, its last writer the one named)
	void merge_again(const std::string& k) {
		Job& j = jobs[k];
		j.again = false;
		const std::optional<std::string> now = wsfiles::read_small(fs::path(j.path));
		if (!now) return fail(j, "the file is gone");
		if (const wsledger::Entry* e = app.workspace_changes().fresh_ledger(j.ws).find(j.path)) {
			std::optional<wsledger::Writer> last;
			for (const wsledger::Writer& w : e->writers)
				if (!j.resolvers.count(w.session) && w.session != j.a_session && (!last || w.last >= last->last)) last = w;
			if (last && last->session != j.b_session) {
				j.b_session = last->session;
				j.label_b = bot_name(last->session, last->bot);
				j.intent_b = intent_of(last->session);
			}
		}
		j.b = *now;
		j.b_before.reset();
		std::fprintf(stderr, "[test] autoconflict: merging %s again (another bot wrote it meanwhile, %d of %d)\n", j.rel.c_str(), j.reruns, kMaxReruns);
		go(k);
	}

	// base / A / B known: merged, or a resolver for the parts in conflict
	void go(const std::string& k) {
		Job& j = jobs[k];
		WorkspaceChanges& changes = app.workspace_changes();
		j.plan = wsauto::decide(j.base, j.a, j.b, j.b_before);
		j.attempts.clear();
		j.first_prompt.clear();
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
				if (!now) return fail(j, "the file is gone");
				j.b = *now;
				j.b_before.reset();
				return go(k);
			}
			if (!changes.write_file(j.ws, j.path, j.plan.result)) return fail(j, "the file could not be written");
			app.docs().reload_changed();
		}
		finish(j, "auto", "auto", j.plan.outcome == wsauto::Outcome::Clean ? j.plan.result : j.b,
			std::format("auto-merged ({}): A {}, B {}", j.plan.why, j.label_a, j.label_b));
		jobs.erase(k);
		notify();
	}

	void remember_done(const std::string& ws, const std::string& path, const std::string& line, const std::string& bot, int64_t at) {
		Done d{ ws, path, line, bot == "auto" ? std::string() : bot, at };
		std::erase_if(self.recent_, [&](const Done& x) { return x.workspace == d.workspace && x.path == d.path; });
		self.recent_.insert(self.recent_.begin(), d);
		std::stable_sort(self.recent_.begin(), self.recent_.end(), [](const Done& x, const Done& y) { return x.at > y.at; });
		if (self.recent_.size() > 20) self.recent_.resize(20);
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
		histories.erase(key_of(j.ws, j.path));
		const std::string file = fs::path(j.path).filename().string();
		std::string line = by == "auto" ? wsauto::merged_line(j.label_a, j.label_b, file)
			: std::format("{} merged the changes of {} and {} in {}", j.resolver_name, j.label_a, j.label_b, file);
		if (!j.attempts.empty()) line += std::format(" ({} attempt)", ordinal(static_cast<int>(j.attempts.size()) + 1));
		remember_done(j.ws, j.path, line, bot, static_cast<int64_t>(std::time(nullptr)));
		std::fprintf(stderr, "[test] autoconflict: merged %s by %s: %s\n", j.rel.c_str(), by.c_str(), summary.c_str());
		toast_merged(j.ws, line);
	}

	void toast_merged(const std::string& ws, const std::string& line) {
		app.toast().show(Toast::Kind::Info, line + " \xC2\xB7 ready for your review", "Review", [this, ws] {
			if (app.workspaces().active_id() != ws) app.workspaces().activate(ws);
			app.workspace_changes().review().open();
		}, 8.0);
	}

	// ---- the resolver bot ----

	// the bot (and engine) of an attempt: the first two the usual resolver (Maestro's session when it runs
	// idle, else [agents] conflict_bot), the third a different one: [agents] conflict_fallback_bot, else the
	// same bot on another installed engine; false when there is none
	struct Pick {
		std::string bot, engine;
		bool view = true; // the workspace's idle Maestro session may take it
	};
	std::optional<Pick> pick(const Job& j, size_t attempt) const {
		const Config& c = app.config();
		const std::string usual = c.agents_conflict_bot.empty() ? std::string("maestro") : c.agents_conflict_bot;
		if (attempt < 2) return Pick{ usual, {}, true };
		const std::string first = j.resolver_bot.empty() ? usual : j.resolver_bot;
		if (!c.agents_conflict_fallback_bot.empty() && c.agents_conflict_fallback_bot != first) return Pick{ c.agents_conflict_fallback_bot, {}, false };
		std::string engine = engine::choice_engine({});
		if (const team::Teammate* t = app.team().find(first)) engine = app.team().plan_run(*t).engine; // where it ran
		for (const auto& e : engine::Registry::get().all())
			if (e && e->id() != engine && app.team().run_facts().usable(e->id())) return Pick{ first, e->id(), false };
		return std::nullopt;
	}

	void stop_resolver(Job& j) {
		if (j.resolver.empty()) return;
		if (session::AgentView* v = app.sessions().session_view(j.resolver); v && v->valid() && v->busy()) v->stop_turn();
	}

	void start_resolver(const std::string& k) {
		Job& j = jobs[k];
		WorkspaceChanges& changes = app.workspace_changes();
		const size_t attempt = j.attempts.size();
		const std::optional<Pick> who = pick(j, attempt);
		if (!who) return give_up(k);
		// the file first gets every change of both that does not conflict (the conflicting parts as B wrote
		// them): the bot merges those parts only; re-checked first (never over a newer write)
		if (attempt == 0) j.given = j.plan.compare.result();
		if (j.group.empty()) {
			const std::optional<std::string> now = wsfiles::read_small(fs::path(j.path));
			if (attempt == 0 && (!now || *now != j.b)) {
				if (++j.tries >= kMaxTries) return fail(j, "the file kept changing");
				return run(k);
			}
			if (now && *now != j.given && !changes.write_file(j.ws, j.path, j.given)) return fail(j, "the file could not be written");
			app.docs().reload_changed();
		} else {
			std::error_code ec;
			fs::create_directories(fs::path(j.path).parent_path(), ec);
			if (!files::write(fs::path(j.path), j.given)) return fail(j, "its merge copy could not be written");
		}
		if (attempt == 0) {
			const wsauto::Side a{ j.label_a, j.intent_a, j.a }, b{ j.label_b, j.intent_b, j.b };
			j.first_prompt = wsauto::prompt(j.plan, j.path, j.rel, a, b);
		}
		const std::string text = attempt == 0 ? j.first_prompt : wsauto::retry_prompt(j.first_prompt, j.attempts, attempt >= 2);
		Sessions& sessions = app.sessions();
		j.resolver.clear();
		j.via_view = false;
		const int gen = ++j.gen;
		// the workspace's Maestro session when it runs and is free
		for (session::AgentView* v : who->view && who->bot == "maestro" ? sessions.open_views() : std::vector<session::AgentView*>{}) {
			if (!v || !v->valid() || v->busy()) continue;
			const session::SessionRecord* r = sessions.find_record(v->key());
			if (!r || r->agent != "maestro" || sessions.workspace_of_session(v->key()) != j.ws) continue;
			// two engines of that very session wrote it: neither judges its own side
			if (session::session_of(j.a_session) == v->key() && session::session_of(j.b_session) == v->key()) continue;
			if (!v->deliver(text)) continue;
			j.resolver = v->key();
			j.resolver_bot = "maestro";
			j.via_view = true;
			break;
		}
		if (j.resolver.empty()) {
			Sessions::Background how;
			how.title = "\xE2\x9A\x99 Resolve conflict \xC2\xB7 " + fs::path(j.rel).filename().string();
			how.agent = who->bot;
			how.engine = who->engine;
			how.mode = "acceptEdits"; // it edits that one file (bypass when the user has it on)
			how.origin = "conflict";
			how.workspace = j.ws;
			std::string cwd = j.group.empty() ? wsreview::place_of(j.path, roots_of(j.ws)).root : files::generic(scratch_dir(j.group));
			if (cwd.empty()) cwd = files::generic(fs::path(j.path).parent_path());
			std::weak_ptr<bool> weak = alive;
			j.resolver_bot = how.agent;
			j.resolver = sessions.start_background(fs::path(cwd), text, how, [this, weak, k, gen](const std::string&, const std::string&, bool failed) {
				const auto l = weak.lock();
				if (!l || !*l) return;
				post_ui([this, weak, k, gen, failed] {
					if (const auto l2 = weak.lock(); l2 && *l2) resolver_done(k, gen, failed, failed ? "its turn failed" : "");
				});
			});
		}
		if (j.resolver.empty()) {
			j.attempts.push_back({ bot_name({}, who->bot), "it could not be started", {} });
			return next_attempt(k);
		}
		j.resolvers.insert(j.resolver);
		j.resolver_name = bot_name(j.resolver, j.resolver_bot);
		if (!who->engine.empty()) j.resolver_name += " on " + engine::Registry::get().short_name(who->engine);
		j.phase = Phase::Resolving;
		j.started = now_ms();
		std::fprintf(stderr, "[test] autoconflict: resolving %s with %s (%s), attempt %zu\n", j.rel.c_str(), j.resolver_name.c_str(), j.resolver.c_str(),
			attempt + 1);
		app.status("Resolving the conflict in {} with {}\xE2\x80\xA6", j.rel, j.resolver_name);
		if (!j.group.empty())
			if (auto g = groups.find(j.group); g != groups.end() && g->second.progress)
				g->second.progress(std::format("Resolving the conflict in `{}` with {}\xE2\x80\xA6", j.rel, j.resolver_name));
		notify();
		start_ticking();
	}

	// a resolver session's turn ended (any engine)
	void on_event(const session::AgentSession& s, const engine::Event& e) {
		const bool end = e.kind == engine::Event::Kind::TurnResult || e.kind == engine::Event::Kind::Exited ||
			(e.kind == engine::Event::Kind::Line && e.json["type"].as_string() == "result");
		if (!end) return;
		for (auto& [k, j] : jobs) {
			if (j.phase != Phase::Resolving || !j.via_view || j.resolver != s.key()) continue;
			if (const session::AgentView* v = app.sessions().session_view(j.resolver); v && v->all_sessions().front() != &s) continue; // another engine of it
			const std::string key = k;
			const int gen = j.gen;
			const bool exited = e.kind == engine::Event::Kind::Exited;
			std::weak_ptr<bool> weak = alive;
			// after the ledger saw its last edit (the same events)
			post_ui([this, weak, key, gen, exited] {
				if (const auto l = weak.lock(); l && *l) resolver_done(key, gen, exited, exited ? "its session ended" : "");
			});
			return;
		}
	}

	// another bot (not a resolver of it) wrote the file since the resolver started
	bool other_wrote(const Job& j) {
		if (!j.group.empty()) {
			const std::optional<std::string> now = wsfiles::read_small(fs::path(j.target));
			return !now || *now != j.b;
		}
		bool other = false;
		if (const wsledger::Entry* e = app.workspace_changes().fresh_ledger(j.ws).find(j.path))
			for (const wsledger::Writer& w : e->writers) other |= !j.resolvers.count(w.session) && w.last > j.started;
		return other;
	}

	void resolver_done(const std::string& k, int gen, bool failed, const std::string& why) {
		auto it = jobs.find(k);
		if (it == jobs.end() || it->second.phase != Phase::Resolving || it->second.gen != gen) return;
		Job& j = it->second;
		WorkspaceChanges& changes = app.workspace_changes();
		const std::optional<std::string> now = wsfiles::read_small(fs::path(j.path));
		// another writer (not the resolver) wrote it meanwhile: merged again from the file as it is now (a
		// bounded number of times), never the user's for that
		if (now && other_wrote(j)) {
			// (its merge is in the file all the same: every conflicting part merged, both sides' other changes
			// there, the other bot's write on top kept: accepted as it is)
			if (j.group.empty()) {
				wsconflict::Compare c = j.plan.compare;
				const wsauto::Verdict v = wsauto::verify(j.plan, j.given, *now);
				if (v.ok && wsauto::attempt_parts(c, *now) >= j.plan.conflicts) {
					std::fprintf(stderr, "[test] autoconflict: %s was written by another bot while %s merged it: the merge is in it, kept\n", j.rel.c_str(),
						j.resolver_name.c_str());
					finish(j, "bot:" + j.resolver_name, j.resolver_bot, *now,
						std::format("resolved by {}: {} (another bot wrote it meanwhile: kept); A {}, B {}", j.resolver_name, v.why, j.label_a, j.label_b));
					jobs.erase(it);
					notify();
					return;
				}
			}
			if (++j.reruns > kMaxReruns) return give_up(k, "other bots kept writing it while it was merged");
			// the resolver's own write, when it was a good merge, is what the other bot's write is merged with
			// (so a write that never saw it does not drop it)
			if (j.group.empty())
				if (const wsledger::Entry* e = changes.fresh_ledger(j.ws).find(j.path))
					for (const wsledger::Writer& w : e->writers) {
						if (w.session != j.resolver || w.after.empty()) continue;
						const std::optional<std::string> merged = changes.baseline(j.ws, w.after);
						wsconflict::Compare c = j.plan.compare;
						if (!merged || !wsauto::verify(j.plan, j.given, *merged).ok || wsauto::attempt_parts(c, *merged) < j.plan.conflicts) continue;
						j.a = *merged;
						j.label_a = std::format("{} and {}", j.label_a, j.label_b);
						std::fprintf(stderr, "[test] autoconflict: %s: %s's merge kept as A\n", j.rel.c_str(), j.resolver_name.c_str());
					}
			std::fprintf(stderr, "[test] autoconflict: %s was written by another bot while %s merged it: merging again\n", j.rel.c_str(),
				j.resolver_name.c_str());
			j.phase = Phase::Waiting;
			j.again = true;
			j.since = now_ms();
			j.tries = 0;
			if (!j.group.empty()) j.attempts.clear();
			notify();
			start_ticking();
			return;
		}
		wsauto::Verdict v;
		if (!now) v = { false, "the file is gone" };
		else if (failed) v = { false, why.empty() ? std::string("its turn failed") : why };
		else v = wsauto::verify(j.plan, j.given, *now);
		std::fprintf(stderr, "[test] autoconflict: verify %s: %s (%s)\n", j.rel.c_str(), v.ok ? "ok" : "rejected", v.why.c_str());
		if (v.ok) {
			if (!j.group.empty()) return wt_resolved(k, *now);
			finish(j, "bot:" + j.resolver_name, j.resolver_bot, *now,
				std::format("resolved by {}: {}; A {}, B {}{}", j.resolver_name, v.why, j.label_a, j.label_b,
					j.attempts.empty() ? std::string() : "; earlier attempts: " + wsauto::attempts_line(j.attempts)));
			jobs.erase(it);
			notify();
			return;
		}
		j.attempts.push_back({ j.resolver_name, v.why, now && *now != j.given ? *now : std::string() });
		// the file put back as it was given (never over a later write): the next attempt starts from it
		if (j.group.empty() && now && *now != j.given) {
			changes.write_file(j.ws, j.path, j.given);
			changes.drop_writer(j.ws, j.path, j.resolver);
			app.docs().reload_changed();
		}
		next_attempt(k);
	}

	// one more attempt (told why the last was not accepted; the third by another bot), else the user's
	void next_attempt(const std::string& k) {
		Job& j = jobs[k];
		const size_t n = j.attempts.size();
		if (n >= 3 || !pick(j, n)) return give_up(k);
		std::fprintf(stderr, "[test] autoconflict: %s attempt %zu not accepted (%s): trying again%s\n", j.rel.c_str(), n, j.attempts.back().why.c_str(),
			n >= 2 ? " with another bot" : "");
		start_resolver(k);
	}

	// every attempt failed: the user's, Compare Writers prefilled with the best attempt
	void give_up(const std::string& k, const std::string& extra = {}) {
		Job& j = jobs[k];
		WorkspaceChanges& changes = app.workspace_changes();
		const int best = wsauto::best_attempt(j.plan.compare, j.attempts);
		const std::string tried = wsauto::attempts_line(j.attempts);
		std::string why = !extra.empty() ? extra
			: j.attempts.empty() ? std::string("no bot could be started to resolve it")
			: std::format("{} attempt{} not accepted: {}", j.attempts.size(), j.attempts.size() == 1 ? "" : "s", tried);
		if (j.group.empty()) {
			if (best >= 0) attempts[key_of(j.ws, j.path)] = j.attempts[static_cast<size_t>(best)].text;
			// the file put back as B left it (never over a later write)
			const std::optional<std::string> now = wsfiles::read_small(fs::path(j.path));
			if (now && *now == j.given && j.given != j.b) {
				changes.write_file(j.ws, j.path, j.b);
				app.docs().reload_changed();
			}
		} else if (best >= 0) {
			files::write(fs::path(j.path), j.attempts[static_cast<size_t>(best)].text); // kept for the user: its best attempt
		}
		fail(j, why);
	}

	// ---- worktrees ----

	// a worktree's conflicting file ready: B read again from the folder (a bot may have written it since)
	void wt_ready(const std::string& k) {
		Job& j = jobs[k];
		j.again = false;
		const std::optional<std::string> now = wsfiles::read_small(fs::path(j.target));
		if (!now) return fail(j, j.rel + " is gone from your folder");
		if (*now != j.b) {
			j.b = *now;
			std::fprintf(stderr, "[test] autoconflict: worktree %s: %s changed in your folder, merged again\n", j.group.c_str(), j.rel.c_str());
		}
		auto g = groups.find(j.group);
		if (g == groups.end()) {
			jobs.erase(k);
			return;
		}
		j.plan = wsauto::decide(j.base, j.a, j.b);
		j.attempts.clear();
		if (j.plan.outcome != wsauto::Outcome::Conflict) {
			for (WtFile& f : g->second.files)
				if (f.rel == j.rel) {
					f.b = j.b;
					f.result = j.plan.result;
					f.resolved = true;
					f.by = "auto";
				}
			jobs.erase(k);
			return wt_check(g->first);
		}
		start_resolver(k);
	}

	void wt_resolved(const std::string& k, const std::string& result) {
		Job& j = jobs[k];
		auto g = groups.find(j.group);
		if (g != groups.end())
			for (WtFile& f : g->second.files)
				if (f.rel == j.rel) {
					f.b = j.b;
					f.result = result;
					f.resolved = true;
					f.by = "bot:" + j.resolver_name;
					f.bot = j.resolver_bot;
					f.attempts = static_cast<int>(j.attempts.size()) + 1;
				}
		std::fprintf(stderr, "[test] autoconflict: worktree %s: %s resolved by %s\n", j.group.c_str(), j.rel.c_str(), j.resolver_name.c_str());
		const std::string name = j.group;
		jobs.erase(k);
		notify();
		if (g != groups.end()) wt_check(name);
	}

	// a file of a worktree run Odin could not merge: the run's apply stops there, nothing written
	void wt_failed_file(Job& j, const std::string& why) {
		const std::string name = j.group, rel = j.rel, ws = j.ws, path = j.path;
		std::fprintf(stderr, "[test] autoconflict: worktree %s: needs you on %s (%s)\n", name.c_str(), rel.c_str(), why.c_str());
		WorktreeItem item;
		item.name = name;
		item.workspace = ws;
		item.rel = rel;
		item.path = j.target;
		item.state = "failed";
		item.text = std::format("Odin could not merge {} from the worktree by itself ({}): nothing in your folder changed, the worktree is kept", rel, why);
		item.attempt = j.attempts.empty() ? std::string() : path;
		item.since = static_cast<int64_t>(std::time(nullptr));
		std::erase_if(wt_failed, [&](const WorktreeItem& x) { return x.name == name && x.rel == rel; });
		wt_failed.push_back(item);
		jobs.erase(key_of_job(j));
		wt_abort(name, std::format("Odin could not merge {} by itself ({})", rel, why));
	}

	std::string key_of_job(const Job& j) const { return j.group.empty() ? key_of(j.ws, j.path) : wt_key(j.group, j.rel); }

	// the run's apply given up: its other files' merges stopped, nothing written
	void wt_abort(const std::string& name, const std::string& why) {
		auto g = groups.find(name);
		if (g == groups.end()) return;
		for (auto it = jobs.begin(); it != jobs.end();) {
			if (it->second.group == name) {
				stop_resolver(it->second);
				it = jobs.erase(it);
			} else ++it;
		}
		auto done = std::move(g->second.done);
		groups.erase(g);
		notify();
		if (done) done(false, why);
	}

	// every file of the run merged: re-checked against the folder, then all written together
	void wt_check(const std::string& name) {
		auto g = groups.find(name);
		if (g == groups.end()) return;
		Group& grp = g->second;
		for (const WtFile& f : grp.files)
			if (!f.resolved) return;
		for (WtFile& f : grp.files) {
			const std::string path = files::generic(fs::path(grp.repo) / f.rel);
			const std::optional<std::string> now = wsfiles::read_small(fs::path(path));
			if (!now) return wt_abort(name, f.rel + " is gone from your folder");
			if (*now == f.b) continue;
			// written in the folder since it was merged: merged again from that (a bounded number of times)
			if (++grp.reruns > kMaxReruns) return wt_abort(name, f.rel + " kept changing in your folder");
			const wsauto::Plan p = wsauto::decide(f.base, f.a, *now);
			f.b = *now;
			std::fprintf(stderr, "[test] autoconflict: worktree %s: %s changed in your folder meanwhile, merged again\n", name.c_str(), f.rel.c_str());
			if (p.outcome != wsauto::Outcome::Conflict) {
				f.result = p.result;
				continue;
			}
			f.resolved = false;
			wt_job(grp, f);
			return;
		}
		// all or nothing: written only now that every file merged
		WorkspaceChanges& changes = app.workspace_changes();
		size_t written = 0, resolved = 0;
		for (const WtFile& f : grp.files) {
			const std::string path = files::generic(fs::path(grp.repo) / f.rel);
			if (f.result != f.b && !changes.write_file(grp.ws, path, f.result)) {
				// (a write refused midway: the ones done are put back, the folder as it was)
				for (const WtFile& back : grp.files) {
					if (&back == &f) break;
					if (back.result != back.b) changes.write_file(grp.ws, files::generic(fs::path(grp.repo) / back.rel), back.b);
				}
				app.docs().reload_changed();
				return wt_abort(name, f.rel + " could not be written");
			}
			++written;
			resolved += f.by != "auto";
		}
		app.docs().reload_changed();
		std::fprintf(stderr, "[test] autoconflict: worktree %s merged %zu file(s) (%zu by a resolver bot)\n", name.c_str(), written, resolved);
		std::error_code ec;
		fs::remove_all(scratch_dir(name), ec);
		std::erase_if(wt_failed, [&](const WorktreeItem& x) { return x.name == name; });
		const Group done_group = std::move(grp);
		groups.erase(g);
		if (done_group.wrote) {
			std::vector<Written> w;
			for (const WtFile& f : done_group.files) w.push_back({ f.rel, f.b, f.result });
			done_group.wrote(w);
		}
		const std::string note = resolved == 0
			? std::format("merged with your folder's changes ({} file{}, no line in conflict)", written, written == 1 ? "" : "s")
			: std::format("merged with your folder's changes ({} file{}; the lines both changed in {} merged by a resolver bot)", written,
				  written == 1 ? "" : "s", resolved);
		if (done_group.done) done_group.done(true, note);
		// recorded as merges (after the run's own attribution): the review credits both, Undo puts the folder's version back
		for (const WtFile& f : done_group.files) {
			if (f.result == f.a || f.result == f.b) continue; // one side only: nothing merged
			const std::string path = files::generic(fs::path(done_group.repo) / f.rel);
			wsledger::Merge m;
			m.by = f.by;
			m.a = done_group.session;
			m.b = f.b_session;
			m.before = changes.put_blob(done_group.ws, f.b);
			m.result = changes.put_blob(done_group.ws, f.result);
			changes.set_merge(done_group.ws, path, m,
				std::format("worktree {} merged with the folder ({}): A {}, B {}", done_group.name, f.by == "auto" ? "auto" : f.by.substr(4),
					done_group.label_a, f.label_b));
			const std::string file = fs::path(f.rel).filename().string();
			std::string line = f.by == "auto" ? wsauto::merged_line(done_group.label_a, f.label_b, file)
				: std::format("{} merged the changes of {} and {} in {}", f.by.substr(4), done_group.label_a, f.label_b, file);
			if (f.attempts > 1) line += std::format(" ({} attempt)", ordinal(f.attempts));
			remember_done(done_group.ws, path, line, f.by == "auto" ? std::string("auto") : f.bot, static_cast<int64_t>(std::time(nullptr)));
			if (f.by != "auto") toast_merged(done_group.ws, line);
		}
		notify();
	}

	// a conflicting file of the run to a resolver bot (as a live conflict: both intents, the diffs, verified)
	void wt_job(Group& grp, WtFile& f) {
		Job j;
		j.ws = grp.ws;
		j.group = grp.name;
		j.rel = f.rel;
		j.target = files::generic(fs::path(grp.repo) / f.rel);
		j.path = files::generic(scratch_dir(grp.name) / f.rel);
		j.since = now_ms();
		j.base = f.base;
		j.a = f.a;
		j.b = f.b;
		j.a_session = grp.session;
		j.label_a = grp.label_a;
		j.intent_a = intent_of(grp.session);
		j.b_session = f.b_session;
		j.label_b = f.label_b;
		j.intent_b = f.b_session.empty() ? std::string("changes made in the folder while the worktree's bot worked (by the user or a tool)")
										 : intent_of(f.b_session);
		const std::string k = wt_key(grp.name, f.rel);
		jobs[k] = std::move(j);
		std::fprintf(stderr, "[test] autoconflict: worktree %s: %s in conflict, to a resolver bot\n", grp.name.c_str(), f.rel.c_str());
		start_ticking();
		notify();
	}

	// ---- after a restart: what it merged and the user has not reviewed yet ----

	void restore() {
		if (!app.workspaces().ready()) return;
		restored = true;
		restore_timer.cancel();
		WorkspaceChanges& changes = app.workspace_changes();
		size_t n = 0;
		for (const wslist::Entry& we : app.workspaces().list().items) {
			for (const wsledger::Entry& e : changes.fresh_ledger(we.id).files) {
				if (e.merge.by.empty() || wsledger::open_conflict(e)) continue;
				const std::optional<std::string> now = wsfiles::read_small(fs::path(e.path));
				if (now && wsledger::is_viewed(e, wsledger::stamp_of(true, wsledger::hash_text(*now)))) continue;
				std::string label_a = bot_name(e.merge.a, {}), label_b = e.merge.b.empty() ? std::string("your folder") : bot_name(e.merge.b, {});
				for (const wsledger::Writer& w : e.writers) {
					if (w.session == e.merge.a && !w.bot.empty()) label_a = bot_name(w.session, w.bot);
					if (w.session == e.merge.b && !w.bot.empty()) label_b = bot_name(w.session, w.bot);
				}
				const std::string file = fs::path(e.path).filename().string();
				const std::string by = e.merge.by == "auto" ? std::string() : e.merge.by.substr(e.merge.by.find(':') + 1);
				const std::string line = by.empty() ? wsauto::merged_line(label_a, label_b, file)
					: std::format("{} merged the changes of {} and {} in {}", by, label_a, label_b, file);
				std::string bot;
				if (!by.empty())
					for (const team::Teammate& t : app.team().members())
						if (by == t.name || by.starts_with(t.name + " on ")) bot = t.id;
				const int64_t at = (e.resolved_at > 0 ? e.resolved_at : e.last) / 1000;
				if (std::any_of(self.recent_.begin(), self.recent_.end(), [&](const Done& d) { return d.workspace == we.id && d.path == e.path; })) continue;
				remember_done(we.id, e.path, line, bot.empty() ? std::string("auto") : bot, at);
				++n;
			}
		}
		std::fprintf(stderr, "[test] autoconflict: restored %zu unreviewed merge(s)\n", n);
		if (n) notify();
	}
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
	// the merges of an earlier run the user has not reviewed yet: their Activity items again
	m.restore_timer.start(0.5, true, [&m] { m.restore(); });
}

bool ConflictResolver::automatic() const { return impl_->app.config().agents_conflicts != "ask"; }

std::optional<ConflictResolver::Status> ConflictResolver::status(const std::string& workspace, const std::string& path) const {
	const auto it = impl_->jobs.find(key_of(workspace, path));
	if (it == impl_->jobs.end()) return std::nullopt;
	const Impl::Job& j = it->second;
	const std::string file = fs::path(path).filename().string();
	switch (j.phase) {
	case Impl::Phase::Waiting:
		if (j.again)
			return Status{ "waiting", std::format("Another bot changed {} while it was merged: merging it again once it is done\xE2\x80\xA6", file), {},
				wsauto::attempts_line(j.attempts) };
		return Status{ "waiting", std::format("Merging the changes to {} once both bots are done with it\xE2\x80\xA6", file), {}, {} };
	case Impl::Phase::Resolving: {
		std::string text = std::format("Resolving conflict in {} with {}\xE2\x80\xA6", file, j.resolver_name);
		if (!j.attempts.empty()) text += std::format(" ({} attempt; {})", ordinal(static_cast<int>(j.attempts.size()) + 1), wsauto::attempts_line(j.attempts));
		return Status{ "resolving", text, j.resolver_bot, wsauto::attempts_line(j.attempts) };
	}
	default: return std::nullopt;
	}
}

std::string ConflictResolver::history(const std::string& workspace, const std::string& path) const {
	const auto it = impl_->histories.find(key_of(workspace, path));
	return it == impl_->histories.end() ? std::string() : wsauto::attempts_line(it->second);
}

std::vector<ConflictResolver::WorktreeItem> ConflictResolver::worktree_items() const {
	std::vector<WorktreeItem> out = impl_->wt_failed;
	for (const auto& [k, j] : impl_->jobs) {
		if (j.group.empty() || (j.phase != Impl::Phase::Waiting && j.phase != Impl::Phase::Resolving)) continue;
		WorktreeItem item;
		item.name = j.group;
		item.workspace = j.ws;
		item.rel = j.rel;
		item.path = j.target;
		item.state = j.phase == Impl::Phase::Resolving ? "resolving" : "waiting";
		item.bot = j.phase == Impl::Phase::Resolving ? j.resolver_bot : std::string();
		item.session = j.phase == Impl::Phase::Resolving ? j.resolver : std::string();
		const std::string file = fs::path(j.rel).filename().string();
		item.text = j.phase == Impl::Phase::Resolving
			? std::format("Resolving conflict in {} (from the worktree) with {}\xE2\x80\xA6", file, j.resolver_name)
			: std::format("Merging {} from the worktree with your folder's changes\xE2\x80\xA6", file);
		if (!j.attempts.empty())
			item.text += std::format(" ({} attempt; {})", ordinal(static_cast<int>(j.attempts.size()) + 1), wsauto::attempts_line(j.attempts));
		item.since = j.since / 1000;
		out.push_back(std::move(item));
	}
	return out;
}

void ConflictResolver::dismiss(const std::string& workspace, const std::string& path) {
	std::erase_if(recent_, [&](const Done& d) { return d.workspace == workspace && d.path == path; });
	impl_->notify();
}

void ConflictResolver::dismiss_worktree(const std::string& name, const std::string& rel) {
	std::erase_if(impl_->wt_failed, [&](const WorktreeItem& x) { return x.name == name && (rel.empty() || x.rel == rel); });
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

void ConflictResolver::worktree_refused(const WorktreeApply& run, std::function<void(bool, const std::string&)> done,
	std::function<void(const std::string&)> progress) {
	Impl& m = *impl_;
	if (!automatic() || run.files.empty()) {
		done(false, "");
		return;
	}
	if (m.groups.count(run.name)) {
		done(false, "it is being merged already");
		return;
	}
	dismiss_worktree(run.name, {});
	std::weak_ptr<bool> weak = m.alive;
	run_async([&m, weak, run, done, progress] {
		std::vector<Impl::WtFile> out;
		std::string why;
		const ProcessResult top = Process::run({ "git", "-C", run.worktree, "rev-parse", "--show-toplevel" }, fs::path(run.worktree));
		std::string wt_top = top.out;
		while (!wt_top.empty() && (wt_top.back() == '\n' || wt_top.back() == '\r')) wt_top.pop_back();
		if (top.exit_code != 0 || wt_top.empty()) why = "its worktree is gone";
		for (const std::string& rel : run.files) {
			if (!why.empty()) break;
			Impl::WtFile f;
			f.rel = rel;
			const ProcessResult show = Process::run({ "git", "-C", wt_top, "show", run.base + ":" + rel }, fs::path(wt_top));
			const std::optional<std::string> a = wsfiles::read_small(fs::path(wt_top) / rel), b = wsfiles::read_small(fs::path(run.repo) / rel);
			if (!a || !b || show.exit_code != 0) {
				why = rel + " was added or deleted on one side";
				break;
			}
			f.base = show.out;
			f.a = *a;
			f.b = *b;
			out.push_back(std::move(f));
		}
		post_ui([&m, weak, run, out, why, done, progress]() mutable {
			if (const auto l = weak.lock(); !l || !*l) return;
			if (!why.empty()) {
				std::fprintf(stderr, "[test] autoconflict: worktree %s not merged (%s)\n", run.name.c_str(), why.c_str());
				done(false, why);
				return;
			}
			Impl::Group g;
			g.name = run.name;
			g.repo = run.repo;
			g.worktree = run.worktree;
			g.ws = run.workspace.empty() ? m.app.workspaces().active_id() : run.workspace;
			g.session = run.session;
			g.bot = run.bot;
			g.label_a = m.bot_name(run.session, run.bot);
			g.done = std::move(done);
			g.wrote = run.wrote;
			g.progress = std::move(progress);
			WorkspaceChanges& changes = m.app.workspace_changes();
			int conflicts = 0;
			for (Impl::WtFile& f : out) {
				// B: whoever changed the folder's file (its ledger's last writer), else the user
				const std::string path = files::generic(fs::path(run.repo) / f.rel);
				if (const wsledger::Entry* e = changes.fresh_ledger(g.ws).find(path)) {
					const wsledger::Writer* last = nullptr;
					for (const wsledger::Writer& w : e->writers)
						if (w.session != run.session && (!last || w.last >= last->last)) last = &w;
					if (last) {
						f.b_session = last->session;
						f.label_b = m.bot_name(last->session, last->bot);
					}
				}
				if (f.label_b.empty()) f.label_b = "your folder";
				const wsauto::Plan p = wsauto::decide(f.base, f.a, f.b);
				f.conflict = p.outcome == wsauto::Outcome::Conflict;
				f.resolved = !f.conflict;
				f.result = p.result;
				conflicts += f.conflict;
				std::fprintf(stderr, "[test] autoconflict: worktree %s: %s %s (%s)\n", run.name.c_str(), f.rel.c_str(), f.conflict ? "conflict" : "clean",
					p.why.c_str());
			}
			g.files = std::move(out);
			const std::string name = g.name;
			Impl::Group& grp = m.groups[name] = std::move(g);
			if (conflicts == 0) return m.wt_check(name);
			for (Impl::WtFile& f : grp.files)
				if (f.conflict) m.wt_job(grp, f);
			m.tick();
		});
	});
}

void ConflictResolver::test(const std::string& what) {
	Impl& m = *impl_;
	if (what == "dump") {
		static const char* const kPhase[] = { "waiting", "resolving", "failed", "done" };
		std::fprintf(stderr, "[test] autoconflict: mode=%s jobs=%zu recent=%zu worktrees=%zu\n", automatic() ? "auto" : "ask", m.jobs.size(), recent_.size(),
			m.groups.size());
		for (const auto& [k, j] : m.jobs)
			std::fprintf(stderr, "[test] autoconflict:   %s %s %s%s\n", kPhase[static_cast<int>(j.phase)], j.path.c_str(), j.note.c_str(),
				j.attempts.empty() ? "" : (" [" + wsauto::attempts_line(j.attempts) + "]").c_str());
		for (const Done& d : recent_) std::fprintf(stderr, "[test] autoconflict:   done %s: %s\n", d.path.c_str(), d.text.c_str());
		for (const WorktreeItem& w : worktree_items())
			std::fprintf(stderr, "[test] autoconflict:   worktree %s %s %s: %s\n", w.name.c_str(), w.state.c_str(), w.rel.c_str(), w.text.c_str());
	} else if (what.starts_with("undo:")) {
		const std::string path = what.substr(5);
		undo(m.app.workspaces().active_id(), files::generic(fs::path(path)));
	} else if (what == "scan") {
		m.scan();
	}
}

} // namespace ed
