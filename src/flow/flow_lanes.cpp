// The engines of one chat, each in a git worktree of its own (docs/engines.md "Several engines at once"; the chat's
// side: session/agent_view_folders), and the branches of a flow's fan-out: the same registry, cards, Worktrees sheet
// and safe retire as a delegation's worktree (flow/flow_worktree.cpp).
//
//  - Made all at once from the folder as it is, written down (<config>/worktrees/runs.json) before an engine starts.
//  - The chat says who still works in one (AgentView::holds_copy). Whatever ended it, its turn's end, Stop, Force
//    Stop, the workspace stopped, the engine removed, the chat closed, is seen the same way by a sweep: what it changed
//    waits on a card, a worktree with no change goes. Odin closed in the middle: read at the next start.
//  - Apply keeps the run's copy (refs/odin/worktrees/<name>) and the files before and after
//    (<config>/worktrees/<name>.undo), so Undo takes exactly that out again; Restore makes a discarded one's
//    worktree again.
#include "flow/flow_center.hpp"

#include "app/editor_app.hpp"
#include "core/file_lock.hpp"
#include "core/files.hpp"
#include "core/raven.hpp"
#include "core/ui_kit.hpp"
#include "editor/document_manager.hpp"
#include "engine/engine.hpp"
#include "flow/orchestrator.hpp"
#include "flow/worktrees.hpp"
#include "session/agent_view.hpp"
#include "session/lanes.hpp"
#include "session/sessions.hpp"
#include "workspace/workspace_changes.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <format>
#include <memory>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace ed {

using flow::wtruns::Run;
using flow::wtruns::State;

namespace {

fs::path worktrees_root() { return files::config_dir() / "worktrees"; }

int64_t epoch_ms() {
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string one_line(std::string s, size_t max) {
	for (char& c : s)
		if (c == '\n' || c == '\t') c = ' ';
	if (s.size() <= max) return s;
	size_t cut = max;
	while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0) == 0x80) --cut;
	return s.substr(0, cut) + "\xE2\x80\xA6";
}

std::string engine_name(const std::string& id) { return engine::Registry::get().short_name(id); }

// Odin's card of a run (its links name it: a card read back from the chat's history has no id)
bool card_of(const session::Block& b, const std::string& name) {
	return b.kind == session::Block::Kind::Text &&
		(b.tool_id == "report-wt-" + name || (b.origin.kind == session::Block::Origin::Kind::Editor && b.text.find(":" + name + ")") != std::string::npos));
}

bool has_card(session::AgentView& v, const std::string& name) {
	const std::vector<session::Block>& blocks = v.session().conversation().blocks();
	return std::any_of(blocks.begin(), blocks.end(), [&](const session::Block& b) { return card_of(b, name); });
}

bool open_run(const Run& r) { return r.state == State::Ready || r.state == State::Kept; }

} // namespace

fs::path FlowCenter::undo_dir(const std::string& name) { return worktrees_root() / (name + ".undo"); }

// ---------------------------------------------------------------------------
//  Made
// ---------------------------------------------------------------------------

void FlowCenter::lane_copies(const std::string& session, const std::string& cwd, const std::string& fanout, const std::vector<std::string>& engines,
	const std::string& task, std::function<void(const std::vector<LaneCopy>&, const std::string&)> done) {
	load_worktrees();
	std::vector<std::pair<std::string, std::string>> wanted; // engine, the worktree's name
	const int64_t now = epoch_ms();
	for (const std::string& e : engines) wanted.emplace_back(e, flow::wtruns::worktree_name(e + "-" + fanout, now));
	std::weak_ptr<bool> alive = alive_;
	run_async_slow([this, alive, session, cwd, fanout, task, wanted, done = std::move(done), now] {
		std::vector<std::pair<LaneCopy, std::string>> made; // with the commit it starts from
		std::string error;
		for (const auto& [engine, name] : wanted) {
			const flow::WorktreeResult w = flow::make_worktree(fs::path(cwd), worktrees_root(), name);
			if (!w.error.empty()) {
				error = w.error;
				break;
			}
			made.push_back({ { engine, name, w.path, w.top, files::generic(session::find_repo_root(fs::path(cwd))), w.note }, w.base });
		}
		if (!error.empty()) { // all or none: nobody was in them
			for (const auto& [c, base] : made) {
				std::string kept, why;
				flow::retire_worktree(fs::path(cwd), fs::path(c.top), worktrees_root(), base, flow::wtruns::keep_ref(c.name), kept, why);
			}
			made.clear();
		}
		post_ui([this, alive, session, cwd, fanout, task, made, error, done, now] {
			const auto a = alive.lock();
			if (!a || !*a) return;
			std::vector<LaneCopy> copies;
			const session::SessionRecord* rec = app_.sessions().find_record(session);
			for (const auto& [c, base] : made) {
				Run r;
				r.name = c.name;
				r.top = c.top;
				r.path = c.folder;
				r.base = base;
				r.cwd = cwd;
				r.caller = session;
				r.workspace = app_.sessions().workspace_of_session(session);
				r.bot = engine_name(c.engine);
				r.teammate = rec ? rec->agent : std::string();
				const session::AgentView* v = app_.sessions().session_view(session);
				const session::AgentSession* s = v ? v->lane_session(c.engine) : nullptr;
				r.session = s ? s->writer_key() : session;
				r.task = one_line(task, 200);
				r.created = now;
				r.kind = "lane";
				r.group = fanout;
				r.engine = c.engine;
				r.pid = static_cast<int64_t>(FileLock::this_pid());
				flow::wtruns::upsert(wt_reg_, std::move(r));
				copies.push_back(c);
				std::fprintf(stderr, "[test] worktree: lane %s of %s in %s\n", c.engine.c_str(), session.c_str(), c.top.c_str());
			}
			if (!copies.empty()) save_worktrees();
			else std::fprintf(stderr, "[test] worktree: no lane worktree: %s\n", error.c_str());
			done(copies, error);
			if (!copies.empty() && !lanes_timer_.active()) lanes_timer_.start(0.5, true, [this] { sweep_lanes(); });
		});
	});
}

// ---------------------------------------------------------------------------
//  Ended
// ---------------------------------------------------------------------------

void FlowCenter::sweep_lanes() {
	const int64_t me = static_cast<int64_t>(FileLock::this_pid());
	std::vector<std::string> done;
	bool any = false;
	for (const Run& r : wt_reg_.runs) {
		if (r.kind != "lane" || r.state != State::Running || r.pid != me) continue;
		any = true;
		if (wt_busy_.count(r.name)) continue;
		session::AgentView* v = app_.sessions().session_view(r.caller);
		if (v) v->leave_copies();
		if (!v || !v->holds_copy(r.name)) done.push_back(r.name);
	}
	if (!any) lanes_timer_.cancel();
	for (const std::string& name : done) settle_run(name);
}

void FlowCenter::settle_run(const std::string& name) {
	const Run* r = wt_reg_.find(name);
	if (!r || wt_busy_.count(name)) return;
	const std::string path = r->top, base = r->base;
	wt_busy_.insert(name);
	std::weak_ptr<bool> alive = alive_;
	run_async([this, alive, name, path, base] {
		std::string patch, error;
		std::vector<std::string> list;
		flow::diff_worktree(fs::path(path), base, patch, list, error);
		post_ui([this, alive, name, patch, list, error] {
			const auto a = alive.lock();
			if (!a || !*a) return;
			wt_busy_.erase(name);
			Run* r = wt_reg_.find(name);
			if (!r) return;
			std::fprintf(stderr, "[test] worktree: %s done, %zu file(s) %s\n", name.c_str(), list.size(), error.c_str());
			r->pid = 0;
			if (patch.empty() && error.empty()) {
				r->state = State::Running; // (retire: it changed nothing)
				retire(name, false);
				return;
			}
			r->state = error.empty() ? State::Ready : State::Kept;
			r->files = list;
			const Run copy = *r;
			save_worktrees();
			worktree_card(name, error.empty() ? std::string() : "\xE2\x9A\xA0 _What it changed could not be read: " + error + "_");
			if (copy.kind != "lane") return;
			tell_lanes(name);
			size_t waiting = 0;
			for (const Run* o : flow::wtruns::group_runs(wt_reg_, copy.group)) {
				if (o->state == State::Running) return;
				waiting += open_run(*o);
			}
			app_.status("{} result{} to compare and apply: the cards in the chat", waiting, waiting == 1 ? "" : "s");
		});
	});
}

void FlowCenter::lanes_shown(const std::string& session) {
	load_worktrees();
	session::AgentView* v = app_.sessions().session_view(session);
	if (!v) return;
	std::vector<Run> mine;
	for (const Run& r : wt_reg_.runs)
		if (r.caller == session && !r.kind.empty() && r.state != State::Running) mine.push_back(r);
	for (const Run& r : mine) {
		if (!has_card(*v, r.name) && (!open_run(r) || r.files.empty())) continue;
		run_card(r, {}); // (its card as it was saved may be behind)
		if (r.kind == "lane" && open_run(r)) tell_lanes(r.name);
	}
}

std::string FlowCenter::run_card_text(const Run& r) {
	const std::string kept = r.ref.empty() ? std::string() : "a copy is kept as_ `" + r.ref + "`";
	std::error_code ec;
	std::string text;
	switch (r.state) {
	case State::Running: return "_" + r.bot + " is at work in its worktree_ `" + r.top + "`";
	case State::Ready:
	case State::Kept: return flow::wtruns::ready_line(r, r.files.size());
	case State::Applied: {
		text = "\xE2\x9C\x93 _" + r.bot + "'s changes are in your folder._";
		if (fs::is_directory(undo_dir(r.name) / "after", ec)) text += "\n[Undo](odin-review:wt-undo:" + r.name + ")";
		bool others = false; // of its fan-out, still waiting
		if (r.kind == "lane")
			for (const Run* o : flow::wtruns::group_runs(wt_reg_, r.group)) others |= open_run(*o);
		if (others) text += (text.back() == ')' ? " \xC2\xB7 " : "\n") + ("[Discard the rest](odin-review:wt-rest:" + r.name + ")");
		return text;
	}
	case State::Discarded: break;
	}
	if (kept.empty()) return r.files.empty() ? "_" + r.bot + " changed no file: its worktree was removed._" : "_" + r.bot + "'s changes were discarded._";
	return "_" + r.bot + "'s changes are not in your folder: " + kept + "\n[Restore](odin-review:wt-restore:" + r.name + ")";
}

// One card a run, replaced as it goes on, and those of the others of its fan-out (what they offer changes with it)
void FlowCenter::run_card(const Run& run, const std::string& more) {
	session::AgentView* chat = app_.sessions().session_view(run.caller);
	if (!chat) return;
	session::Conversation& conv = chat->session().conversation();
	auto write = [&](const Run& r, const std::string& text, bool make) {
		for (size_t i = conv.size(); i-- > 0;) {
			session::Block& b = conv.block(i);
			if (!card_of(b, r.name)) continue;
			if (b.text != text) {
				b.text = text;
				++b.revision;
			}
			return;
		}
		if (!make) return;
		conv.add_report("wt-" + r.name, text, false, r.bot, r.task);
		session::Block& b = conv.block(conv.size() - 1);
		b.origin = { session::Block::Origin::Kind::Editor, {}, {} }; // Odin's words: no engine's answer
		b.fanout.clear();
	};
	if (!run.group.empty())
		for (const Run* o : flow::wtruns::group_runs(wt_reg_, run.group))
			if (o->name != run.name && o->state != State::Running) write(*o, run_card_text(*o), false);
	write(run, run_card_text(run) + (more.empty() ? "" : "\n\n" + more), true);
	if (chat->session().on_changed) chat->session().on_changed();
	chat->save_history();
}

// what every engine of the chat should know of a fan-out's changes: whose are in the folder, whose are not
void FlowCenter::tell_lanes(const std::string& name) {
	const Run* r = wt_reg_.find(name);
	session::AgentView* v = r && r->kind == "lane" ? app_.sessions().session_view(r->caller) : nullptr;
	if (!v) return;
	std::string text;
	for (const Run* o : flow::wtruns::group_runs(wt_reg_, r->group)) {
		if (o->state == State::Running) continue;
		std::string files;
		for (size_t i = 0; i < std::min<size_t>(o->files.size(), 8); ++i) files += (i ? ", " : "") + o->files[i];
		if (o->files.size() > 8) files += std::format(" and {} more", o->files.size() - 8);
		const char* what = o->state == State::Applied ? "applied by the user: they are in the folder now"
			: o->state == State::Discarded            ? "discarded by the user: they are not in the folder"
													  : "not applied yet: they are not in the folder";
		if (!o->files.empty()) text += std::format("\n- {}'s changes ({}): {}", o->bot, files, what);
	}
	if (text.empty()) return;
	v->note_lanes("worktrees:" + r->group, std::format("The engines asked \"{}\" each worked in a git worktree of their own. You are in the session's folder again, {}. Where their "
															   "changes are:{}",
											   r->task, r->cwd, text));
}

// ---------------------------------------------------------------------------
//  Compared, discarded, taken back
// ---------------------------------------------------------------------------

std::string FlowCenter::lane_answer(const Run& run) {
	const session::AgentView* v = app_.sessions().session_view(run.caller);
	std::string out;
	if (v)
		for (const session::Block& b : const_cast<session::AgentView*>(v)->session().conversation().blocks())
			if (b.kind == session::Block::Kind::Text && b.fanout == run.group && b.origin.kind == session::Block::Origin::Kind::Engine && b.origin.engine == run.engine)
				out += (out.empty() ? "" : "\n\n") + b.text;
	return out.empty() ? "_" + run.bot + "'s answer is not in the chat shown._" : out;
}

void FlowCenter::compare_runs(const std::string& name) {
	const Run* one = wt_reg_.find(name);
	if (!one) return;
	std::vector<Run> runs;
	bool working = false;
	for (const Run* r : flow::wtruns::group_runs(wt_reg_, one->group)) {
		working |= r->state == State::Running;
		if (open_run(*r)) runs.push_back(*r);
	}
	if (runs.empty() && open_run(*one)) runs.push_back(*one);
	if (runs.empty()) {
		app_.status("Nothing left to compare: every result was applied or discarded.");
		return;
	}
	if (working) app_.status("One of the engines is still at work: its result is not in the comparison yet.");
	std::weak_ptr<bool> alive = alive_;
	run_async([this, alive, name, runs] {
		std::vector<std::pair<std::string, std::string>> read; // patch, error
		for (const Run& r : runs) {
			std::string patch, error;
			std::vector<std::string> list;
			flow::diff_worktree(fs::path(r.top), r.base, patch, list, error);
			read.emplace_back(std::move(patch), std::move(error));
		}
		post_ui([this, alive, name, runs, read] {
			const auto a = alive.lock();
			if (!a || !*a) return;
			flow::Choice c;
			c.session = runs.front().caller;
			c.title = runs.front().task;
			c.use = "Apply";
			c.hint = "Apply puts that engine's changes in your folder, all or nothing; your own changes stay and Undo takes it out again. Compare again to apply another one on top.";
			c.second = "Discard All\xE2\x80\xA6";
			c.stop = "Close";
			std::vector<std::string> names;
			for (size_t i = 0; i < runs.size(); ++i) {
				flow::Branch b;
				b.label = runs[i].bot;
				b.teammate = runs[i].teammate;
				b.engine = runs[i].engine;
				if (const session::AgentView* v = app_.sessions().session_view(runs[i].caller))
					if (const session::AgentSession* s = v->lane_session(runs[i].engine)) b.model = s->model();
				b.report = lane_answer(runs[i]);
				if (!read[i].second.empty()) b.report += "\n\n**Its changes could not be read**: " + read[i].second;
				b.patch = read[i].first;
				b.files = runs[i].files;
				b.worktree = runs[i].top;
				c.branches.push_back(std::move(b));
				names.push_back(runs[i].name);
			}
			std::fprintf(stderr, "[test] worktree: comparing %zu result(s)\n", names.size());
			open_choice(c, [this, names, name](int pick) {
				if (pick >= 0 && static_cast<size_t>(pick) < names.size()) worktree_action(names[static_cast<size_t>(pick)], "apply");
				else if (pick == -1) discard_rest(name, true, false);
			});
		});
	});
}

void FlowCenter::discard_rest(const std::string& name, bool all, bool confirmed) {
	const Run* one = wt_reg_.find(name);
	if (!one) return;
	std::vector<std::string> names;
	std::string who;
	for (const Run* r : flow::wtruns::group_runs(wt_reg_, one->group)) {
		if (!open_run(*r) || wt_busy_.count(r->name) || (!all && r->name == name)) continue;
		names.push_back(r->name);
		who += (who.empty() ? "" : ", ") + r->bot;
	}
	if (names.empty()) {
		app_.status("Nothing left to discard.");
		return;
	}
	if (!confirmed && !confirm(app_.window(), "Discard Changes",
						  "Discard the changes of " + who + " without applying them? Their worktrees are removed; Odin keeps a copy in the repository for a while "
						  "(Restore, in Bots: Worktrees)."))
		return;
	for (const std::string& n : names) retire(n, false);
}

void FlowCenter::undo_run(const std::string& name, bool confirmed) {
	Run* r = wt_reg_.find(name);
	std::error_code ec;
	if (!r || r->state == State::Running || wt_busy_.count(name) || !fs::is_directory(undo_dir(name) / "after", ec)) {
		app_.status("Nothing to undo: that run is not applied, or what its files were is not kept any more.");
		return;
	}
	// its copy went with the retention: the folder has the only one
	if (r->state == State::Applied && r->ref.empty() && !confirmed &&
		!confirm(app_.window(), "Undo", "The copy Odin kept of " + r->bot + "'s changes was deleted since: taken out of your folder, they are gone. Undo anyway?"))
		return;
	const std::string cwd = r->cwd, workspace = r->workspace, session = r->session, teammate = r->teammate;
	const std::vector<std::string> list = r->files;
	const fs::path repo = session::find_repo_root(fs::path(cwd));
	for (const std::string& f : list) app_.workspace_changes().bot_before(workspace, repo / f, session, teammate);
	wt_busy_.insert(name);
	std::weak_ptr<bool> alive = alive_;
	run_async([this, alive, name, cwd, workspace, session, teammate, list, repo] {
		std::string error;
		const bool ok = flow::undo_apply(fs::path(cwd), undo_dir(name), error);
		post_ui([this, alive, name, ok, error, workspace, session, teammate, list, repo] {
			const auto a = alive.lock();
			if (!a || !*a) return;
			wt_busy_.erase(name);
			std::fprintf(stderr, "[test] worktree: %s undo %s %s\n", name.c_str(), ok ? "ok" : "refused", error.c_str());
			Run* r = wt_reg_.find(name);
			if (!r) return;
			if (!ok) {
				worktree_card(name, "\xE2\x9A\xA0 _Not undone: you changed the same lines since. Nothing in your folder changed._");
				app_.status("Not undone: {}", error);
				return;
			}
			for (const std::string& f : list) app_.workspace_changes().bot_after(workspace, repo / f, session, teammate);
			app_.docs().reload_changed();
			std::error_code ec2;
			fs::remove_all(undo_dir(name), ec2);
			if (r->state == State::Applied) r->state = State::Discarded;
			save_worktrees();
			worktree_card(name, {});
			tell_lanes(name);
		});
	});
}

void FlowCenter::restore_run(const std::string& name) {
	const Run* r = wt_reg_.find(name);
	if (!r || r->state != State::Discarded || r->ref.empty() || wt_busy_.count(name)) {
		app_.status("Nothing to restore: no copy of that run is kept.");
		return;
	}
	const std::string cwd = r->cwd, top = r->top, ref = r->ref;
	wt_busy_.insert(name);
	std::weak_ptr<bool> alive = alive_;
	run_async([this, alive, name, cwd, top, ref] {
		std::string error;
		const bool ok = flow::restore_worktree(fs::path(cwd), fs::path(top), worktrees_root(), ref, error);
		post_ui([this, alive, name, ok, error] {
			const auto a = alive.lock();
			if (!a || !*a) return;
			wt_busy_.erase(name);
			std::fprintf(stderr, "[test] worktree: %s restore %s %s\n", name.c_str(), ok ? "ok" : "refused", error.c_str());
			Run* r = wt_reg_.find(name);
			if (!r) return;
			if (!ok) {
				app_.status("Not restored: {}", error);
				return;
			}
			r->state = State::Ready;
			save_worktrees();
			worktree_card(name, {});
			tell_lanes(name);
		});
	});
}

// ---------------------------------------------------------------------------
//  The branches of a flow's fan-out
// ---------------------------------------------------------------------------

void FlowCenter::branch_made(const flow::BranchTree& t) {
	load_worktrees();
	Run r;
	// (the branch may work in a subfolder of the worktree)
	fs::path top(t.path);
	while (top.has_parent_path() && !files::same_path(top.parent_path(), worktrees_root()) && top != top.parent_path()) top = top.parent_path();
	r.top = files::generic(top);
	r.name = top.filename().string();
	r.path = t.path;
	r.base = t.base;
	r.cwd = t.cwd;
	r.caller = t.session;
	r.workspace = app_.sessions().workspace_of_session(t.session);
	r.bot = t.label;
	r.teammate = t.teammate;
	r.session = t.session;
	r.task = one_line(t.task, 200);
	r.created = epoch_ms();
	r.kind = "flow";
	r.group = t.run + ":" + t.step + ":" + t.session;
	r.engine = t.engine;
	r.pid = static_cast<int64_t>(FileLock::this_pid());
	std::fprintf(stderr, "[test] worktree: branch %s in %s\n", t.label.c_str(), r.top.c_str());
	flow::wtruns::upsert(wt_reg_, std::move(r));
	save_worktrees();
}

void FlowCenter::branch_retired(const flow::BranchTree& t, const std::string& applied) {
	for (Run& r : wt_reg_.runs) {
		if (r.path != t.path || r.kind != "flow" || r.state != State::Running) continue;
		r.state = State::Ready; // (not "it changed nothing": a failed branch's work is only in its worktree)
		if (!applied.empty()) r.files = flow::wtruns::patch_files(applied);
		const std::string name = r.name;
		save_worktrees();
		return retire(name, !applied.empty(), applied);
	}
}

void FlowCenter::branch_kept(const flow::BranchTree& t) {
	std::string name;
	for (const Run& r : wt_reg_.runs)
		if (r.path == t.path && r.kind == "flow" && r.state == State::Running) name = r.name;
	if (name.empty()) return;
	// its bot is being stopped: read a moment later
	auto timer = std::make_shared<Timer>();
	timer->start(2.0, false, [this, timer, name, alive = std::weak_ptr<bool>(alive_)]() mutable {
		if (const auto a = alive.lock(); a && *a) settle_run(name);
		post_ui([timer = std::move(timer)] {});
	});
}

} // namespace ed
