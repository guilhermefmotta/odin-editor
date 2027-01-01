// "Run in a worktree" (docs/plans/multitasking.md B3e): a fork or a delegation of a git folder runs in a
// git worktree Odin made for it (flow/worktrees: from the caller's checkout as it is, its uncommitted
// changes included), so no other bot (nor the user) sees its edits while it works. Any engine: the
// worktree is only the folder the bot's session starts in (Claude Code, Codex and the other ACP agents).
//
//  - Asked for by the Send menu's "Run in a Worktree", the MCP `delegate` tool's `isolate`, or
//    [agents] worktree ("ask": a fork whose message names a file the chat is editing asks first; "always";
//    "never"). A folder that is no repository never gets one: it runs in the folder, the file claims
//    (workspace/claims_center) keep the bots apart, and nothing here depends on git for it.
//  - Shown: the worktree joins the chat's places (Sessions::add_session_place, what the MCP add_place does),
//    its card says where it runs; the Worktrees sheet ("Bots: Worktrees…") lists every run whose worktree is
//    still there, across restarts (<config>/worktrees/runs.json, flow/worktree_runs).
//  - At its end its changes wait there as a patch; its card and the sheet offer
//      Apply changes  git apply --check, then git apply on the caller's folder (all or nothing: a file the
//                     user changed meanwhile in the same lines makes git refuse; nothing changes, the
//                     worktree is kept), recorded in the workspace's ledger; then the worktree is retired.
//      Show diff      its patch in an editor tab.
//      Discard        retired: what it holds is committed in its own detached HEAD and kept under
//                     refs/odin/worktrees/<name>, then `git worktree remove` WITHOUT --force.
//    Nothing is reset or forced; a worktree git will not remove cleanly is kept (state "kept") and said so.
//    A run that changed nothing has its worktree retired at once.
//  - A chat's engines each in a worktree, and a flow's branches, are runs of the same registry: flow/flow_lanes.
#include "flow/flow_center.hpp"

#include "activity/activity_hub.hpp"
#include "app/editor_app.hpp"
#include "core/config.hpp"
#include "core/file_lock.hpp"
#include "core/files.hpp"
#include "core/modal_panel.hpp"
#include "core/process.hpp"
#include "core/raven.hpp"
#include "core/rich_list.hpp"
#include "core/ui_kit.hpp"
#include "editor/document_manager.hpp"
#include "flow/worktrees.hpp"
#include "session/agent_view.hpp"
#include "session/session_workspace.hpp"
#include "session/sessions.hpp"
#include "workspace/conflict_resolver.hpp"
#include "workspace/workspace.hpp"
#include "workspace/workspace_changes.hpp"
#include "workspace/workspace_roots.hpp"
#include "workspace/workspaces_panel.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <format>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace ed {

using flow::wtruns::Run;
using flow::wtruns::State;

namespace {

fs::path run_worktrees_dir() { return files::config_dir() / "worktrees"; }
fs::path runs_file() { return run_worktrees_dir() / "runs.json"; }

int64_t epoch_ms() {
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// a run of a window of Odin that is still open (this one's own, before it has any, are an earlier run's)
bool other_window(int64_t pid) { return pid != static_cast<int64_t>(FileLock::this_pid()) && process_alive(static_cast<long long>(pid)); }
bool as_written(int64_t) { return true; }

std::string trimmed(std::string s) {
	while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
	return s;
}

// the worktree's top (its path may be a subfolder of it: a project of a monorepo)
std::string top_of(const std::string& path) {
	const std::string t = trimmed(Process::run({ "git", "-C", path, "rev-parse", "--show-toplevel" }, fs::path(path)).out);
	return t.empty() ? path : t;
}

RichList::Seg seg(std::string text, RichList::Tone tone = RichList::Tone::Text) {
	RichList::Seg s;
	s.text = std::move(text);
	s.tone = tone;
	return s;
}

RichList::Seg chip(const std::string& label, const std::string& action, RichList::Tone tone, const std::string& tip) {
	RichList::Seg b = seg(label, tone);
	b.action = action;
	b.right = true;
	b.chip = true;
	b.size = -1.0f;
	b.tip = tip;
	return b;
}

} // namespace

bool FlowCenter::can_isolate(const std::string& folder) { return !folder.empty() && flow::in_git_repo(fs::path(folder)); }

bool FlowCenter::want_worktree(const std::string& cwd, bool chosen, const std::vector<std::string>& overlap) {
	switch (flow::wtruns::isolate_choice(app_.config().agents_worktree, can_isolate(cwd), chosen, !overlap.empty())) {
	case flow::wtruns::Isolate::Yes: return true;
	case flow::wtruns::Isolate::No: return false;
	case flow::wtruns::Isolate::Ask: break;
	}
	if (wt_ask_answer_ >= 0) { // EDITOR_RUN flow:wt:ask:yes|no answers the dialog
		std::fprintf(stderr, "[test] worktree: asked (the chat edits %s), answered %s\n", overlap.front().c_str(), wt_ask_answer_ ? "yes" : "no");
		return wt_ask_answer_ == 1;
	}
	return confirm(app_.window(), "Run in a Worktree?",
		"This chat is editing " + fs::path(overlap.front()).filename().string() +
			". Run the fork in a git worktree of its own? Its changes come back as a diff you apply or discard. "
			"Cancel: it runs in the folder, and its edits of that file wait until the chat is done with it.");
}

// ---- the registry ----

void FlowCenter::load_worktrees() {
	if (wt_loaded_) return;
	wt_loaded_ = true;
	std::string text;
	if (files::read(runs_file(), text)) {
		if (auto reg = flow::wtruns::parse(text, other_window)) wt_reg_ = std::move(*reg);
		if (auto reg = flow::wtruns::parse(text, as_written)) wt_saved_ = std::move(*reg);
	}
	// a worktree removed by hand meanwhile: nothing to act on any more
	std::error_code ec;
	for (Run& r : wt_reg_.runs)
		if ((r.state == State::Ready || r.state == State::Kept) && !fs::exists(r.top, ec)) r.state = State::Discarded;
	flow::wtruns::prune(wt_reg_, epoch_ms());
	// what Undo needs goes with its run
	for (const auto& e : fs::directory_iterator(run_worktrees_dir(), ec)) {
		const std::string file = e.path().filename().string();
		if (std::error_code no; file.ends_with(".undo") && !wt_reg_.find(std::string_view(file).substr(0, file.size() - 5))) fs::remove_all(e.path(), no);
	}
	// an engine of a chat, or a flow's branch, at work when Odin stopped: what it left is read
	std::vector<std::string> left;
	for (const Run& r : wt_reg_.runs)
		if (r.state == State::Kept && !r.kind.empty() && r.files.empty()) left.push_back(r.name);
	for (const std::string& name : left) settle_run(name);
}

void FlowCenter::save_worktrees() {
	std::error_code ec;
	fs::create_directories(run_worktrees_dir(), ec);
	// another window's runs stay as it wrote them
	FileLock lock;
	const bool locked = lock.acquire_wait(run_worktrees_dir() / "runs.lock", 1000);
	flow::wtruns::Registry disk;
	if (std::string text; files::read(runs_file(), text))
		if (auto reg = flow::wtruns::parse(text, as_written)) disk = std::move(*reg);
	wt_reg_ = flow::wtruns::merge(wt_saved_, wt_reg_, disk);
	files::write(runs_file(), flow::wtruns::to_json(wt_reg_).dump() + "\n");
	if (locked) lock.release();
	wt_saved_ = wt_reg_;
	// the chats whose runs wait for the user (the Activity shows them as needing you)
	std::map<std::string, int> per;
	for (const Run& r : wt_reg_.runs)
		if (r.state == State::Ready && !r.caller.empty()) ++per[r.caller];
	app_.activity().set_asks("worktree", per);
	if (wt_modal_ && wt_modal_->visible()) fill_worktrees();
}

Run* FlowCenter::run_of_delegation(const std::string& id) {
	for (Run& r : wt_reg_.runs)
		if (!id.empty() && r.id == id) return &r;
	return nullptr;
}

// ---- the run's life ----

void FlowCenter::watch_worktree(const std::string& id) {
	std::weak_ptr<bool> alive = alive_;
	orch_->when_done(id, [this, alive, id](const flow::Delegation&) {
		// after the other end listeners (the report block is in the chat first)
		post_ui([this, alive, id] {
			if (const auto a = alive.lock(); a && *a) worktree_done(id);
		});
	});
}

void FlowCenter::worktree_made(const std::string& id, const std::string& path) {
	const flow::Delegation* d = orch_->delegation(id);
	if (!d) return;
	load_worktrees();
	Run r;
	r.top = top_of(path);
	r.name = fs::path(r.top).filename().string();
	r.id = id;
	r.path = path;
	r.base = d->outcome.base;
	r.cwd = d->args.cwd;
	r.caller = d->caller;
	r.workspace = app_.sessions().workspace_of_session(d->caller);
	r.bot = d->args.teammate_name.empty() ? d->args.teammate : d->args.teammate_name;
	r.teammate = d->args.teammate;
	r.session = d->callee;
	r.task = d->args.task;
	r.created = epoch_ms();
	r.pid = static_cast<int64_t>(FileLock::this_pid());
	const std::string top = r.top;
	flow::wtruns::upsert(wt_reg_, std::move(r));
	save_worktrees();
	std::fprintf(stderr, "[test] worktree: %s runs in %s\n", id.c_str(), top.c_str());
	// where it lives, as a place of the chat (the user sees it; the MCP add_place does the same)
	std::string message;
	if (!d->caller.empty()) app_.sessions().add_session_place(d->caller, fs::path(top), message);
	mirror(id, "progress", "in a worktree of its own: " + top);
	app_.status("{} runs in a worktree of its own: {}", d->args.teammate_name.empty() ? std::string("The bot") : d->args.teammate_name, top);
}

void FlowCenter::worktree_card(const std::string& name, const std::string& line) {
	const Run* r = wt_reg_.find(name);
	if (!r || r->caller.empty()) return;
	session::AgentView* chat = app_.sessions().session_view(r->caller);
	if (!chat) return;
	if (!r->kind.empty()) return run_card(*r, line);
	const flow::Delegation* d = r->id.empty() ? nullptr : orch_->delegation(r->id);
	session::Conversation& conv = chat->session().conversation();
	const std::string a = r->id.empty() ? std::string() : "report-dlg-" + r->id;
	const std::string b = d && !d->tool_use_id.empty() ? "report-" + d->tool_use_id : std::string();
	bool found = false;
	for (size_t i = conv.size(); !a.empty() && i-- > 0;) {
		session::Block& blk = conv.block(i);
		if (blk.kind != session::Block::Kind::Text || (blk.tool_id != a && (b.empty() || blk.tool_id != b))) continue;
		blk.text += "\n\n" + line;
		if (!blk.expanded.empty()) blk.expanded += "\n\n" + line;
		++blk.revision;
		found = true;
		break;
	}
	if (!found) conv.add_notice(line);
	if (chat->session().on_changed) chat->session().on_changed();
	chat->save_history();
}

void FlowCenter::worktree_done(const std::string& id) {
	const flow::Delegation* d = orch_->delegation(id);
	Run* r = run_of_delegation(id);
	if (!d || !r || r->state != State::Running) return;
	if (d->outcome.patch.empty()) {
		std::fprintf(stderr, "[test] worktree: %s changed nothing\n", id.c_str());
		retire(r->name, false);
		return;
	}
	r->state = State::Ready;
	r->pid = 0;
	// who did the work: what Apply writes is theirs in the review (the ledger), not the editor's
	if (!d->callee.empty()) r->session = d->callee;
	if (r->teammate.empty()) r->teammate = d->args.teammate;
	r->files = flow::wtruns::patch_files(d->outcome.patch);
	if (r->files.empty()) r->files = d->outcome.files;
	const Run copy = *r;
	save_worktrees();
	std::fprintf(stderr, "[test] worktree: %s ready, %zu file(s) to apply\n", id.c_str(), copy.files.size());
	worktree_card(copy.name, flow::wtruns::ready_line(copy, copy.files.size()));
	app_.status("{}'s run in a worktree finished: Apply changes or Discard on its card", copy.bot);
}

void FlowCenter::retire(const std::string& name, bool applied, const std::string& patch) {
	Run* r = wt_reg_.find(name);
	if (!r) return;
	const std::string cwd = r->cwd, top = r->top, base = r->base, ref = flow::wtruns::keep_ref(name);
	const bool undoable = r->kind == "lane"; // applied: its copy stays, Undo takes nothing away for good
	app_.sessions().end_sessions_in(fs::path(top)); // its bot's session ends first: Windows keeps a folder a process runs in
	const int keep_days = app_.config().agents_worktree_keep_days, keep_max = app_.config().agents_worktree_keep_max;
	wt_busy_.insert(name);
	std::weak_ptr<bool> alive = alive_;
	run_async([this, alive, name, cwd, top, base, ref, applied, patch, keep_days, keep_max, undoable] {
		std::string kept, error;
		const bool ok = flow::retire_worktree(cwd, top, run_worktrees_dir(), base, ref, kept, error);
		// applied: its ref goes once what it keeps is what is in the folder now (more than that: kept)
		if (ok && applied && !undoable && !kept.empty() && flow::drop_applied_ref(fs::path(cwd), base, kept, patch)) kept.clear();
		// the retention of the kept copies of this repository ([agents] worktree_keep_days / _max)
		std::vector<std::string> pruned;
		if (ok) {
			std::vector<flow::wtruns::KeptRef> refs;
			for (const flow::KeptRefInfo& k : flow::kept_refs(fs::path(cwd))) refs.push_back({ k.name, k.time });
			const auto now_s = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
			pruned = flow::wtruns::refs_to_prune(std::move(refs), static_cast<int64_t>(now_s), keep_days, keep_max);
			flow::delete_kept_refs(fs::path(cwd), pruned);
		}
		post_ui([this, alive, name, ok, kept, error, top, applied, pruned] {
			const auto a = alive.lock();
			if (!a || !*a) return;
			wt_busy_.erase(name);
			Run* r = wt_reg_.find(name);
			if (!r) return;
			std::fprintf(stderr, "[test] worktree: %s retired=%d kept=%s %s\n", name.c_str(), ok ? 1 : 0, kept.c_str(), error.c_str());
			const bool nothing = r->state == State::Running; // it changed nothing (retired at its end)
			const std::string kind = r->kind;
			r->pid = 0;
			if (!ok) {
				r->state = State::Kept;
				save_worktrees();
				worktree_card(name, std::string(applied ? "\xE2\x9C\x93 _Applied to your folder._ " : "") + "\xE2\x9A\xA0 _Its worktree was kept: " + error + "_");
				app_.status("The worktree was kept: {}", error);
				if (kind == "lane") tell_lanes(name);
				return;
			}
			r->state = applied ? State::Applied : State::Discarded;
			r->ref = kept;
			if (!pruned.empty()) {
				for (Run& other : wt_reg_.runs)
					if (std::find(pruned.begin(), pruned.end(), other.ref) != pruned.end()) other.ref.clear();
				std::fprintf(stderr, "[test] worktree: %zu kept cop%s past the retention deleted\n", pruned.size(), pruned.size() == 1 ? "y" : "ies");
				app_.status("Deleted {} kept cop{} of discarded runs (older than {} days or past the newest {})", pruned.size(), pruned.size() == 1 ? "y" : "ies",
					app_.config().agents_worktree_keep_days, app_.config().agents_worktree_keep_max);
			}
			const std::string caller = r->caller, workspace = r->workspace;
			save_worktrees();
			// it is no place of the chat any more, and no change of its workspace (its files are gone)
			if (!workspace.empty()) app_.workspace_changes().folder_left(workspace, files::generic(fs::path(top)), {});
			const auto& roots = app_.workspace().roots().list();
			for (size_t i = roots.size(); i-- > 0;)
				if (files::same_path(roots[i].path, fs::path(top))) app_.workspace().remove_folder(i);
			if (!caller.empty()) {
				const fs::path file = session::session_workspace_file(caller);
				if (auto ws = WorkspaceFile::load(file)) {
					const size_t before = ws->folders.size();
					for (size_t i = ws->folders.size(); i-- > 0;) {
						if (!files::same_path(ws->folders[i], fs::path(top))) continue;
						ws->folders.erase(ws->folders.begin() + static_cast<std::ptrdiff_t>(i));
						if (i < ws->names.size()) ws->names.erase(ws->names.begin() + static_cast<std::ptrdiff_t>(i));
					}
					if (ws->folders.size() != before) ws->save(file);
				}
			}
			if (kind == "lane") {
				tell_lanes(name);
				return worktree_card(name, {});
			}
			if (kind == "flow") { // (the flow says what it applied)
				if (!nothing && !applied && !kept.empty()) worktree_card(name, {});
				return;
			}
			if (nothing) {
				worktree_card(name, "_It changed nothing: its worktree was removed._");
				return;
			}
			worktree_card(name, applied ? "\xE2\x9C\x93 _Applied to your folder; its worktree was removed" +
											  (kept.empty() ? std::string(".") : ", what it held past that is kept as `" + kept + "`.") + "_"
										: "_Discarded: its worktree was removed" + (kept.empty() ? std::string(".") : ", its changes are kept as `" + kept + "`.") + "_");
		});
	});
}

bool FlowCenter::worktree_action(const std::string& given, const std::string& action, bool confirmed) {
	load_worktrees();
	std::string name = given;
	if (const Run* byid = run_of_delegation(given)) name = byid->name;
	Run* r = wt_reg_.find(name);
	if (!r) {
		app_.status("That run's worktree is not known any more (look under {})", files::generic(run_worktrees_dir()));
		return false;
	}
	if (action == "undo") return undo_run(name, confirmed), true;
	if (action == "restore") return restore_run(name), true;
	if (action == "compare") return compare_runs(name), true;
	if (action == "rest") return discard_rest(name, false, confirmed), true;
	if (action == "open") {
		Ropen_url(("file://" + files::generic(fs::path(r->top))).c_str());
		return true;
	}
	if (wt_busy_.count(name)) {
		app_.status("That run's worktree is being handled already.");
		return false;
	}
	const bool open = r->state == State::Ready || r->state == State::Kept;
	if (!open) {
		app_.status("That run's worktree is {} already.", std::string(flow::wtruns::state_name(r->state)));
		return false;
	}
	if (action == "discard") {
		if (!confirmed && !confirm(app_.window(), "Discard Changes",
							   "Remove this run's worktree without applying its changes? Odin keeps them in the repository as " +
								   flow::wtruns::keep_ref(name) + " (git diff and git checkout bring them back)."))
			return false;
		retire(name, false);
		return true;
	}
	if (action != "apply" && action != "diff") return false;
	// its changes read again from the worktree (what is there now: after a restart too)
	const std::string path = r->path.empty() ? r->top : r->path, base = r->base, cwd = r->cwd;
	const std::string workspace = r->workspace, session = r->session, teammate = r->teammate;
	if (action == "apply") // one at a time in a folder: the second one is checked against what the first one wrote
		for (const std::string& other : wt_busy_)
			if (const Run* o = wt_reg_.find(other); o && o->state != State::Running && files::same_path(fs::path(o->cwd), fs::path(cwd)) && wt_applying_.count(other)) {
				app_.status("Another run is being applied to that folder: again in a moment.");
				return false;
			}
	if (action == "apply") wt_applying_.insert(name);
	const bool undoable = r->kind == "lane";
	wt_busy_.insert(name);
	std::weak_ptr<bool> alive = alive_;
	run_async([this, alive, name, path, base, cwd, action, workspace, session, teammate, undoable] {
		std::string patch, error;
		std::vector<std::string> list;
		flow::diff_worktree(path, base, patch, list, error);
		const std::string repo = top_of(cwd);
		post_ui([this, alive, name, patch, list, error, cwd, repo, action, workspace, session, teammate, path, base, undoable] {
			const auto a = alive.lock();
			if (!a || !*a) return;
			wt_busy_.erase(name);
			if (!error.empty() || patch.empty()) wt_applying_.erase(name);
			if (!error.empty()) {
				app_.status("Its worktree's changes could not be read: {}", error);
				return;
			}
			if (action == "diff") {
				const fs::path file = run_worktrees_dir() / (name + ".patch");
				files::write(file, patch.empty() ? std::string("# no change\n") : patch);
				app_.docs().open(file);
				std::fprintf(stderr, "[test] worktree: %s diff %zu bytes\n", name.c_str(), patch.size());
				return;
			}
			if (patch.empty()) {
				app_.status("Nothing to apply: the worktree holds no change.");
				retire(name, false);
				return;
			}
			// their baselines first (the caller's workspace's ledger: the review shows what applying changed, as
			// the bot's work: its session and its bot, not the editor's)
			for (const std::string& f : list) app_.workspace_changes().bot_before(workspace, fs::path(repo) / f, session, teammate);
			wt_busy_.insert(name);
			run_async([this, alive, name, patch, list, cwd, repo, workspace, session, teammate, path, base, undoable] {
				std::string err;
				// all or nothing: checked first; a file the user changed in the same lines makes git refuse
				// (an engine's run: the files as they are now and right after, for Undo)
				bool ok = !undoable || flow::save_files(fs::path(repo), list, undo_dir(name) / "before");
				if (!ok) err = "what Undo needs could not be written to " + files::generic(undo_dir(name));
				const bool unsaved = !ok;
				ok = ok && flow::apply_patch(fs::path(cwd), patch, err);
				if (ok && undoable) flow::save_files(fs::path(repo), list, undo_dir(name) / "after");
				post_ui([this, alive, name, ok, err, list, repo, patch, workspace, session, teammate, path, base, undoable, unsaved] {
					const auto a2 = alive.lock();
					if (!a2 || !*a2) return;
					wt_busy_.erase(name);
					if (ok || unsaved) wt_applying_.erase(name);
					std::fprintf(stderr, "[test] worktree: %s apply %s %s\n", name.c_str(), ok ? "ok" : "refused", err.c_str());
					if (unsaved) {
						app_.status("Not applied: {}", err);
						return;
					}
					if (!ok) {
						// overlapping changes: a 3-way merge per file first (workspace/conflict_resolver); only a true conflict is the user's
						const std::string why = trimmed(err);
						// (busy until it is merged or given up: no second Apply or a Discard meanwhile; the worktree and its ref
						// stay until the merged files are in the folder)
						ConflictResolver::WorktreeApply wa;
						wa.name = name;
						wa.repo = repo;
						wa.worktree = path;
						wa.base = base;
						wa.files = list;
						wa.workspace = workspace;
						wa.session = session;
						wa.bot = teammate;
						if (undoable)
							wa.wrote = [name](const std::vector<ConflictResolver::Written>& files) {
								std::error_code ec;
								fs::remove_all(undo_dir(name), ec);
								for (const ConflictResolver::Written& w : files)
									// (a plain pair, not a structured binding: MSVC takes those for captures in a lambda)
									for (const std::pair<const char*, const std::string*>& copy : { std::pair<const char*, const std::string*>{ "before", &w.before }, std::pair<const char*, const std::string*>{ "after", &w.result } }) {
										const fs::path to = undo_dir(name) / copy.first / fs::path(w.rel);
										fs::create_directories(to.parent_path(), ec);
										files::write(to, *copy.second);
									}
							};
						wt_busy_.insert(name);
						ConflictResolver::of(app_).worktree_refused(wa, [this, alive, name, why, list, repo, workspace, session, teammate](bool merged, const std::string& note) {
							const auto a3 = alive.lock();
							if (!a3 || !*a3) return;
							wt_busy_.erase(name);
							wt_applying_.erase(name);
							if (!merged) {
								worktree_card(name, "\xE2\x9A\xA0 _Not applied (" + (note.empty() ? why : note) + "): nothing in your folder changed, the worktree is kept._");
								app_.status("Not applied: {}", note.empty() ? why : note);
								return;
							}
							// the merged files are the bot's work too (its session and its bot, as a clean apply)
							for (const std::string& f : list) app_.workspace_changes().bot_after(workspace, fs::path(repo) / f, session, teammate);
							worktree_card(name, "\xE2\x9C\x93 _Applied: " + note + "._");
							app_.status("Applied {} file{} from the worktree ({})", list.size(), list.size() == 1 ? "" : "s", note);
							retire(name, true);
						}, [this, alive, name](const std::string& doing) {
							if (const auto a3 = alive.lock(); a3 && *a3) worktree_card(name, "_" + doing + " (your folder is not touched until every file is merged)_");
						});
						return;
					}
					for (const std::string& f : list) app_.workspace_changes().bot_after(workspace, fs::path(repo) / f, session, teammate);
					app_.docs().reload_changed();
					app_.status("Applied {} file{} from the worktree", list.size(), list.size() == 1 ? "" : "s");
					retire(name, true, patch);
				});
			});
		});
	});
	return true;
}

// the kept copies of discarded runs deleted (the Worktrees sheet's Delete Kept Copies): every
// refs/odin/worktrees/* of the repositories Odin's runs were in, but those of runs still open
void FlowCenter::delete_kept_copies(bool confirmed) {
	load_worktrees();
	std::vector<std::string> repos, open;
	for (const Run& r : wt_reg_.runs) {
		if (!r.cwd.empty() && std::find(repos.begin(), repos.end(), r.cwd) == repos.end()) repos.push_back(r.cwd);
		if (r.state == State::Running || r.state == State::Ready || r.state == State::Kept) open.push_back(flow::wtruns::keep_ref(r.name));
	}
	if (repos.empty()) return;
	if (!confirmed && !confirm(app_.window(), "Delete Kept Copies",
						  "Delete the kept copies of discarded bot runs (git refs under refs/odin/worktrees/)? Their changes cannot be brought back after "
						  "this. Runs waiting to be applied are not touched."))
		return;
	std::weak_ptr<bool> alive = alive_;
	run_async([this, alive, repos, open] {
		size_t n = 0;
		for (const std::string& repo : repos) {
			std::vector<std::string> names;
			for (const flow::KeptRefInfo& k : flow::kept_refs(fs::path(repo)))
				if (std::find(open.begin(), open.end(), k.name) == open.end()) names.push_back(k.name);
			n += flow::delete_kept_refs(fs::path(repo), names);
		}
		post_ui([this, alive, n] {
			const auto a = alive.lock();
			if (!a || !*a) return;
			for (Run& r : wt_reg_.runs)
				if (r.state == State::Discarded || r.state == State::Applied) r.ref.clear();
			save_worktrees();
			std::fprintf(stderr, "[test] worktree: deleted %zu kept copies\n", n);
			app_.status("Deleted {} kept cop{} of discarded runs", n, n == 1 ? "y" : "ies");
		});
	});
}

// ---- the Worktrees sheet ----

void FlowCenter::open_worktrees() {
	load_worktrees();
	if (!wt_modal_) {
		const Rid find = app_.widget("findwidget");
		const Rid overlay = find != R_INVALID_ID ? Rwidget_get_parent(find) : R_INVALID_ID;
		if (overlay == R_INVALID_ID) return;
		wt_modal_ = std::make_unique<ModalPanel>(overlay, files::generic(app_.ui_dir()), "Worktrees", "branch", "worktrees.content");
		wt_modal_->set_size_policy("worktrees", 0.56f, 0.5f);
		wt_list_ = std::make_unique<RichList>();
		wt_list_->set_grouped(true);
		wt_list_->set_empty_text("No bot runs in a worktree of its own. Run one from the Send menu's Run in a Worktree (a git folder).");
		Rwidget_add_child(wt_modal_->content(), wt_list_->widget());
		Rslot_set_fill(wt_list_->widget(), 1.0f);
		wt_list_->on_action = [this](int index, const std::string& action) {
			if (index < 0 || static_cast<size_t>(index) >= wt_rows_.size() || wt_rows_[static_cast<size_t>(index)].empty()) return;
			const std::string name = wt_rows_[static_cast<size_t>(index)];
			std::weak_ptr<bool> alive = alive_;
			post_ui([this, alive, name, action] {
				if (const auto a = alive.lock(); !a || !*a) return;
				if (action == "delete-kept") delete_kept_copies(false);
				else worktree_action(name, action);
			});
		};
	}
	fill_worktrees();
	wt_modal_->open();
}

void FlowCenter::fill_worktrees() {
	if (!wt_list_) return;
	std::vector<RichList::Row> rows;
	wt_rows_.clear();
	const std::string ws = app_.workspaces().active_id();
	const auto list = flow::wtruns::open_runs(wt_reg_, ws);
	bool mine_header = false, other_header = false;
	for (const Run* r : list) {
		const bool mine = !ws.empty() && r->workspace == ws;
		if ((mine && !mine_header) || (!mine && !other_header)) {
			RichList::Row h;
			h.header = true;
			h.line1.push_back(seg(mine ? "THIS WORKSPACE" : "OTHER WORKSPACES", RichList::Tone::Dim));
			rows.push_back(std::move(h));
			wt_rows_.emplace_back();
			(mine ? mine_header : other_header) = true;
		}
		RichList::Row row;
		row.key = r->name;
		RichList::Seg who = seg(r->bot.empty() ? std::string("Bot") : r->bot);
		who.bold = true;
		row.line1.push_back(who);
		RichList::Seg task = seg(" \xC2\xB7 " + r->task, RichList::Tone::Dim);
		task.fill = true;
		row.line1.push_back(task);
		const bool busy = wt_busy_.count(r->name) > 0;
		if (r->state == State::Running) {
			row.line1.push_back(chip("working\xE2\x80\xA6", "", RichList::Tone::Success, "The bot is still at work in it"));
		} else if (!busy) {
			row.line1.push_back(chip("Discard", "discard", RichList::Tone::Danger, "Remove the worktree; its changes are kept as a git ref"));
			row.line1.push_back(chip("Diff", "diff", RichList::Tone::Dim, "Its changes as a patch in a tab"));
			row.line1.push_back(chip("Apply", "apply", RichList::Tone::Info, "git apply to " + r->cwd + " (all or nothing)"));
			if (r->kind == "lane") row.line1.push_back(chip("Compare", "compare", RichList::Tone::Dim, "The engines' results side by side"));
		}
		row.line2.push_back(seg(std::format("{} \xC2\xB7 {} file{} \xC2\xB7 into {}{}", r->top, r->files.size(), r->files.size() == 1 ? "" : "s", r->cwd,
										r->state == State::Kept ? " \xC2\xB7 kept" : ""),
			RichList::Tone::Faint));
		row.line2.push_back(chip("Open Folder", "open", RichList::Tone::Dim, "The worktree in the file manager"));
		rows.push_back(std::move(row));
		wt_rows_.push_back(r->name);
	}
	// what an engine of a chat wrote in the folder: it can be taken out again
	bool applied_header = false;
	std::error_code ec;
	for (auto it = wt_reg_.runs.rbegin(); it != wt_reg_.runs.rend(); ++it) {
		if (it->state != State::Applied || !fs::is_directory(undo_dir(it->name) / "after", ec)) continue;
		if (!std::exchange(applied_header, true)) {
			RichList::Row h;
			h.header = true;
			h.line1.push_back(seg("APPLIED", RichList::Tone::Dim));
			rows.push_back(std::move(h));
			wt_rows_.emplace_back();
		}
		RichList::Row row;
		row.key = "applied:" + it->name;
		RichList::Seg who = seg(it->bot);
		who.bold = true;
		row.line1.push_back(who);
		RichList::Seg task = seg(" \xC2\xB7 " + it->task, RichList::Tone::Dim);
		task.fill = true;
		row.line1.push_back(task);
		row.line1.push_back(chip("Undo", "undo", RichList::Tone::Dim, "Take its changes out of the folder again; what you changed since stays"));
		row.line2.push_back(seg(std::format("{} file{} in {}", it->files.size(), it->files.size() == 1 ? "" : "s", it->cwd), RichList::Tone::Faint));
		rows.push_back(std::move(row));
		wt_rows_.push_back(it->name);
	}
	// the discarded runs whose changes are kept as a git ref (deleted after the retention, or here)
	const auto kept = flow::wtruns::kept_runs(wt_reg_);
	if (!kept.empty()) {
		RichList::Row h;
		h.header = true;
		h.line1.push_back(seg("KEPT COPIES", RichList::Tone::Dim));
		rows.push_back(std::move(h));
		wt_rows_.emplace_back();
		for (const Run* r : kept) {
			RichList::Row row;
			row.key = "kept:" + r->name;
			RichList::Seg who = seg(r->bot.empty() ? std::string("Bot") : r->bot);
			who.bold = true;
			row.line1.push_back(who);
			RichList::Seg task = seg(" \xC2\xB7 " + r->task, RichList::Tone::Dim);
			task.fill = true;
			row.line1.push_back(task);
			row.line2.push_back(seg(std::format("discarded \xC2\xB7 {} file{} kept as {} in {}", r->files.size(), r->files.size() == 1 ? "" : "s", r->ref, r->cwd),
				RichList::Tone::Faint));
			row.line1.push_back(chip("Restore", "restore", RichList::Tone::Dim, "Its worktree again, from the kept copy: to look at it, or apply it after all"));
			rows.push_back(std::move(row));
			wt_rows_.push_back(r->name);
		}
		RichList::Row act;
		act.key = "kept:delete";
		RichList::Seg note = seg(std::format("Kept {} days, the newest {} per repository", app_.config().agents_worktree_keep_days, app_.config().agents_worktree_keep_max),
			RichList::Tone::Faint);
		note.fill = true;
		act.line1.push_back(note);
		act.line1.push_back(chip("Delete Kept Copies", "delete-kept", RichList::Tone::Danger, "Delete the git refs keeping discarded runs' changes (runs waiting to be applied are not touched)"));
		rows.push_back(std::move(act));
		wt_rows_.push_back("*kept*");
	}
	wt_list_->set_rows(std::move(rows));
	wt_modal_->set_badge(list.empty() ? std::string() : std::to_string(list.size()));
}

} // namespace ed
