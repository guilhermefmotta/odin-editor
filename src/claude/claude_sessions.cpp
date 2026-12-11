#include "claude/claude_sessions.hpp"
#include "core/brand.hpp"
#include "engine/engine.hpp"
#include "team/team.hpp"
#include "core/toast.hpp"

#include "claude/handoff.hpp"
#include "claude/inline_rename.hpp"
#include "claude/session_index.hpp"
#include "claude/session_workspace.hpp"

#include "app/clone_sheet.hpp"
#include "app/editor_app.hpp"
#include "app/editor_bridge.hpp"
#include "app/layout.hpp"
#include "app/status_bar.hpp"
#include "core/command_registry.hpp"
#include "core/files.hpp"
#include "core/json.hpp"
#include "core/process.hpp"
#include "core/profile.hpp"
#include "core/ui_kit.hpp"
#include "editor/document_manager.hpp"
#include "git/git.hpp"
#include "panels/claude_integration.hpp"
#include "terminal/terminal_panel.hpp"
#include "remote/host.hpp"
#include "remote/remote_ui.hpp"
#include "workspace/workspace.hpp"
#include "workspace/explorer.hpp"

#include <algorithm>
#include <chrono>
#include <format>
#include <set>

namespace ed {

using claude::SessionRecord;
using claude::Status;

namespace {

int64_t now_seconds() {
	return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string ago(int64_t when) {
	const int64_t d = now_seconds() - when;
	if (when <= 0) return "";
	if (d < 60) return "just now";
	if (d < 3600) return std::format("{}m ago", d / 60);
	if (d < 86400) return std::format("{}h ago", d / 3600);
	return std::format("{}d ago", d / 86400);
}

std::string xml_escape(std::string_view text) {
	std::string out;
	for (char c : text) {
		switch (c) {
		case '&': out += "&amp;"; break;
		case '<': out += "&lt;"; break;
		case '>': out += "&gt;"; break;
		case '"': out += "&quot;"; break;
		default: out += c;
		}
	}
	return out;
}

} // namespace

ClaudeSessions::ClaudeSessions(EditorApp& app) : Module(app) {}
ClaudeSessions::~ClaudeSessions() = default;

// ---------------------------------------------------------------------------
//  Setup
// ---------------------------------------------------------------------------

void ClaudeSessions::init() {
	dir_ = files::config_dir() / "claude";
	records_ = claude::load_records(dir_ / "sessions.tsv");
	approvals_ = std::make_unique<claude::Approvals>(app_);
	build_panel();

	auto& c = app_.commands();
	c.add("claude.toggle", "Claude: Show Agent", "Mod+Alt+J", [this] { toggle(); });
	// in the folder of the current file (several roots: its root), else the first one
	// where it runs is asked (recent repositories / worktrees); the session becomes the context
	c.add("claude.new", "AI: New Session... (choose the engine and the folder)", "", [this] { choose_new_session(); });
	// the primary way in: a workspace is a Claude session (an existing one, or a new one)
	c.add("workspace.new", "New Workspace... (Claude session)", "", [this] { show_start_screen(); });
	claude::BuildLog::set_patterns(app_.config().build_patterns);
	builds_ = std::make_unique<claude::BuildCenter>(app_, [this] {
		std::vector<claude::BuildCenter::Source> out;
		for (const auto& v : views_) {
			if (!v || !v->valid()) continue;
			claude::BuildCenter::Source s;
			s.key = v->key();
			s.title = session_title(v->key());
			s.conversation = &v->session().conversation();
			s.cwd = files::generic(v->session().cwd());
			if (const fs::path t = v->transcript_path(); !t.empty()) s.subagents = t.parent_path() / t.stem() / "subagents";
			out.push_back(std::move(s));
		}
		return out;
	});
	// the builds and tests Claude runs (go build / test, mvn, gradle...): the session in front first
	c.add("builds.show", "Builds... (Claude's builds and tests)", "Mod+Shift+B", [this] {
		const claude::AgentView* front = nullptr;
		for (const auto& v : views_) {
			if (v && v->valid() && v->key() == context_key_) front = v.get();
		}
		builds_->open(front ? front->key() : std::string());
	});
	// session clips: what was kept of a session (a scenario, a command, an id), copied in one click
	c.add("claude.clips", "Session Clips...", "Mod+Shift+Y", [this] {
		const claude::AgentView* v = focus_view();
		show_clips(v ? v->key() : context_key_);
	});
	c.add("claude.clip_selection", "Save Selection to Session Clips", "Mod+Alt+C", [this] { save_selection_clip(); });
	c.add("claude.changes", "Claude: Show / Hide the Session's Changes (AI / GIT CHANGES)", "Mod+Alt+K", [this] {
		if (claude::AgentView* v = focus_view()) v->toggle_changes();
	});
	c.add("claude.new_here", "AI: New Session in the Current Folder (default engine)", "", [this] { new_session(app_.workspace().current_root()); });
	// another engine than the default one: Kiro, an agent of [ai.engines.*] (the Agent Client Protocol)
	c.add("ai.new_with", "AI: New Session with Another Engine...", "", [this] { choose_engine(); });
	c.add("ai.continue_in", "AI: Continue This Session in Another Engine...", "", [this] {
		if (claude::AgentView* v = focus_view()) v->choose_engine();
	});
	for (const auto& e : engine::Registry::get().all()) {
		const std::string id = e->id(), name = e->name();
		c.add("ai.new." + id, std::format("{}: New Session...", name), "", [this, id] { choose_new_session(id); });
	}
	c.add("claude.new_plain", "Claude: New Session without the Team's Orchestrator (plain Claude)", "", [this] { new_session(app_.workspace().current_root(), ""); });
	c.add("claude.open", "Claude: Open Selected Session", "", [this] {
		if (SessionRecord* r = selected()) open_view(*r, false);
	});
	c.add("claude.resume", "Claude: Resume Selected Session", "", [this] {
		if (SessionRecord* r = selected()) open_view(*r, false);
	});
	c.add("claude.transcript", "Claude: Show Transcript", "", [this] {
		if (SessionRecord* r = selected()) open_view(*r, false);
	});
	c.add("claude.review", "Claude: Review Changes", "", [this] {
		if (SessionRecord* r = selected()) open_view(*r, false);
	});
	c.add("claude.terminal", "Claude: Open Selected Session in Terminal", "", [this] {
		if (SessionRecord* r = selected()) open_in_terminal(r->key);
	});
	c.add("claude.stop", "Claude: Stop Session", "", [this] { stop_selected(); });
	// the approval waiting in the most recent session (keyboard, palette)
	auto answer = [this](claude::Block::Answer a) {
		for (auto it = views_.rbegin(); it != views_.rend(); ++it) {
			claude::Conversation& conv = (*it)->session().conversation();
			for (size_t i = 0; i < conv.size(); ++i) {
				const claude::Block& b = conv.blocks()[i];
				if (b.kind == claude::Block::Kind::Approval && b.answer == claude::Block::Answer::Pending) {
					if (a == claude::Block::Answer::AlwaysAllowed) always_allow((*it)->key(), i);
					else (*it)->session().answer(i, a);
					return;
				}
			}
		}
		app_.status("Claude: nothing waits for an approval.");
	};
	c.add("claude.diagnose_changes", "Claude: Diagnose Changes (GIT CHANGES report)", "", [this] {
		if (claude::AgentView* v = focus_view()) v->diagnose_changes();
		else app_.status("Open a Claude session first.");
	});
	c.add("claude.diff_all", "Claude: Diff of the Session's Changes", "", [this] {
		for (auto it = views_.rbegin(); it != views_.rend(); ++it) {
			if ((*it)->valid()) {
				(*it)->show_all_diffs();
				return;
			}
		}
	});
	c.add("claude.allow", "Claude: Allow Once", "", [answer] { answer(claude::Block::Answer::Allowed); });
	c.add("claude.allow_always", "Claude: Always Allow", "", [answer] { answer(claude::Block::Answer::AlwaysAllowed); });
	c.add("claude.deny", "Claude: Deny", "", [answer] { answer(claude::Block::Answer::Denied); });
	c.add("claude.refresh", "Claude: Refresh Sessions", "", [this] { scan_history(); });
	// every session on this machine, not only this workspace's
	c.add("claude.resume_any", "Claude: Switch Session (any project)...", "Mod+Shift+R", [this] {
		ensure_picker();
		picker_->open();
	});
	c.add("claude.switch", "Claude: Switch Session...", "", [this] {
		ensure_picker();
		picker_->open();
	});
	// the session context's places
	c.add("session.add_folder", "Session: Add Folder to Session...", "", [this] {
		app_.workspace().ask_path(Workspace::Ask::Folder, "Add a folder to this session", [this](fs::path folder) {
			if (!context_key_.empty()) {
				// added by hand: no longer among the removed ones
				std::vector<fs::path> removed = claude::load_removed(context_key_);
				std::erase_if(removed, [&](const fs::path& r) { return files::same_path(r, folder); });
				claude::save_removed(context_key_, removed);
			}
			app_.workspace().add_folders({ folder });
		});
	});
	c.add("session.remove_place", "Session: Remove Place...", "", [this] { app_.commands().run("workspace.remove_folder"); });
	// its name: the session in front's, edited in its header (F2 / double-click in the lists)
	c.add("session.rename", "Session: Rename...", "", [this] { rename_focused(); });
	c.add("session.generate_title", "Session: Generate Title", "", [this] {
		const claude::AgentView* v = focus_view();
		const std::string key = v ? v->key() : selected_key_;
		if (key.empty()) return app_.status("No session: open one first.");
		regenerate_title(key);
	});
	c.add("context.back_to_project", "Back to Project", "", [this] {
		if (!app_.workspace().back_to_project()) app_.status("No project to go back to: Open Folder (Mod+Shift+K) opens one.");
	});
	c.add("claude.send_file", "Claude: Send Current File to Session", "", [this] {
		if (Document* doc = app_.docs().current(); doc && !doc->untitled()) send_paths({ doc->path() });
	});

	app_.workspace().on_changed([this](bool switched) { workspace_changed(switched); });
	refresh_list();
	// the history read early, off the UI thread: the start screen and "New Session" folders are ready
	ensure_picker();
	picker_->prefetch();
}

void ClaudeSessions::shutdown() {
	*alive_ = false;
	builds_.reset();
	poll_timer_.cancel();
	save_timer_.cancel();
	for (auto& r : records_) r.status = Status::Stopped;
	save();
	views_.clear(); // ends the processes
	for (const Live& l : live_) {
		std::error_code error;
		fs::remove(l.status_file, error);
	}
}

void ClaudeSessions::build_panel() {
	const Rid page = app_.widget("sb.claude");
	if (page == R_INVALID_ID) return;
	const std::string path = files::generic(app_.ui_dir() / "panels" / "claude.xml");
	panel_ = Rwidget_create_from_xml_file(path.c_str());
	if (panel_ == R_INVALID_ID) return;
	Rslot_set_fill(Rwidget_add_child(page, panel_), 1.0f);
	list_ = Rwidget_find(panel_, "claude.list");
	summary_ = Rwidget_find(panel_, "claude.summary");
}

// ---------------------------------------------------------------------------
//  Sessions
// ---------------------------------------------------------------------------

// the repository of the current root, found on disk (git's status may still be on its way)
fs::path ClaudeSessions::repo() const {
	const fs::path& folder = app_.workspace().current_root();
	return folder.empty() ? fs::path() : claude::find_repo_root(folder);
}

bool ClaudeSessions::in_workspace(const std::string& repo_path, const std::string& cwd) const {
	const WorkspaceRoots& roots = app_.workspace().roots();
	if (roots.empty()) return true;
	if (!cwd.empty() && roots.root_of(fs::path(cwd)) >= 0) return true;
	for (const WorkspaceRoot& r : roots.list()) {
		if (!repo_path.empty() && files::same_path(claude::find_repo_root(r.path), fs::path(repo_path))) return true;
	}
	return false;
}

// Another workspace: the agent tabs of the old one leave the panes (their sessions
// keep running and come back from the list), the list shows the new one's sessions.
void ClaudeSessions::workspace_changed(bool switched) {
	// the context: a session's workspace file, or a project ("" then)
	context_key_ = claude::session_key_of(app_.workspace().file());
	if (switched) {
		for (const auto& v : views_) {
			const SessionRecord* r = record(v->key());
			// the context's own session stays, wherever it runs (a folder above its repositories)
			if (r && r->key != context_key_ && !in_workspace(r->repo, r->cwd)) v->detach();
		}
		selected_key_.clear();
	}
	refresh_list();
	scan_history();
	update_working();
}

SessionRecord* ClaudeSessions::record(const std::string& key) {
	for (auto& r : records_) {
		if (r.key == key) return &r;
	}
	return nullptr;
}

SessionRecord* ClaudeSessions::selected() {
	if (SessionRecord* r = record(selected_key_)) return r;
	app_.status("Claude: select a session first.");
	return nullptr;
}

void ClaudeSessions::save() const { claude::save_records(dir_ / "sessions.tsv", records_); }

void ClaudeSessions::always_allow(const std::string& key, size_t block) {
	claude::AgentView* v = view_of(key);
	if (!v || !approvals_) return;
	if (block < v->session().conversation().size() && v->session().conversation().blocks()[block].request_kind == "elicitation") {
		v->session().answer(block, claude::Block::Answer::Allowed); // an MCP server's question: no rule to keep
		return;
	}
	std::weak_ptr<bool> alive = alive_;
	approvals_->open_editor(v->session(), block, [this, alive, key, block](bool allowed) {
		const auto a = alive.lock();
		if (!a || !*a) return;
		claude::AgentView* view = view_of(key);
		if (!view || block >= view->session().conversation().size()) return;
		// the rule is the editor's; an ACP agent that offers allow_always gets that option too (Claude
		// Code's suggestions would write its own settings: it gets "allow" and the editor's rule answers next time)
		const bool acp_always = view->session().conversation().blocks()[block].acp_always;
		view->session().answer(block, !allowed ? claude::Block::Answer::Denied : acp_always ? claude::Block::Answer::AlwaysAllowed : claude::Block::Answer::Allowed);
	});
}

claude::AgentView* ClaudeSessions::view_of(const std::string& key) {
	for (auto& v : views_) {
		if (v->key() == key) return v.get();
	}
	return nullptr;
}

void ClaudeSessions::choose_engine() {
	if (engine_menu_ != R_INVALID_ID) Rwidget_destroy(engine_menu_);
	engine_menu_ = Rwidget_create(R_WIDGET_MENU);
	const std::string& current = engine::Registry::get().default_id();
	for (const auto& e : engine::Registry::get().all()) {
		const bool installed = e->available();
		const std::string title = std::format("{}{}", e->name(), installed ? "" : "  (not installed)");
		const Rid item = Rmenu_add_item(engine_menu_, title.c_str());
		Rmenu_item_set_checkable(item, R_TRUE);
		Rmenu_item_set_checked(item, e->id() == current);
		Rwidget_set_action(item, ("ai.new." + e->id()).c_str());
	}
	float x = 0, y = 0;
	Rwindow_get_mouse_position(app_.window(), &x, &y);
	Rmenu_open(engine_menu_, app_.window(), x, y);
}

std::string ClaudeSessions::engine_for(const std::string& agent, const std::string& chosen) const {
	if (!chosen.empty()) return chosen;
	// a teammate with an engine of its own (its frontmatter's `engine:`) runs on it
	if (!agent.empty()) {
		if (const team::Teammate* t = app_.team().find(agent); t && !t->engine.empty()) return t->engine;
	}
	return {};
}

std::string ClaudeSessions::new_session(const fs::path& cwd, const std::string& agent, const std::string& chosen_engine) {
	if (cwd.empty()) {
		app_.status("AI: open a folder first.");
		return {};
	}
	const std::string engine_id = engine_for(agent, chosen_engine);
	const fs::path root = claude::find_repo_root(cwd);
	SessionRecord fresh;
	fresh.key = std::format("{}-{}", now_seconds(), ++counter_);
	fresh.repo = files::generic(root);
	fresh.cwd = files::generic(cwd);
	fresh.started = fresh.updated = now_seconds();
	fresh.agent = agent;
	// the engine it runs on (the one chosen, else [ai] engine); "claude" is not written down
	if (const std::string& id = engine::Registry::get().engine(engine_id).id(); id != "claude") fresh.engine = id;
	{
		const engine::Engine& eng = engine::Registry::get().engine(fresh.engine.empty() ? std::string("claude") : fresh.engine);
		if (!eng.available()) {
			const engine::EngineProfile* p = eng.profile_of();
			app_.status("{}: not installed{}", eng.name(), p && !p->install.empty() ? " (" + p->install + ")" : std::string());
		}
		// the model its profile starts with ([ai.engines.<id>] model)
		if (const engine::EngineProfile* p = eng.profile_of(); p && !p->model.empty()) fresh.model = p->model;
	}
	records_.insert(records_.begin(), std::move(fresh));
	SessionRecord& r = records_.front();
	const std::string key = r.key;
	selected_key_ = key;
	// the base of the changes pane: HEAD now
	run_async([this, key, root] {
		const ProcessResult result = Process::run({ "git", "rev-parse", "--verify", "-q", "HEAD" }, root);
		std::string rev = result.exit_code == 0 ? result.out : "";
		while (!rev.empty() && (rev.back() == '\n' || rev.back() == '\r')) rev.pop_back();
		post_ui([this, key, rev] {
			if (SessionRecord* rec = record(key); rec && rec->base_rev.empty()) {
				rec->base_rev = rev.empty() ? claude::kEmptyTree : rev;
				save();
				if (claude::AgentView* v = view_of(key)) v->refresh_changes();
			}
		});
	});
	open_view(*record(key), true);
	save();
	refresh_list();
	// the new session is the context (its tab stays: its folder is one of the places)
	switch_to_session(key);
	return key;
}

void ClaudeSessions::continue_in(const std::string& key, const std::string& engine_id) {
	const SessionRecord* r = record(key);
	claude::AgentView* v = view_of(key);
	if (!r || !v) return;
	const engine::Engine& from = engine::Registry::get().engine(r->engine.empty() ? std::string("claude") : r->engine);
	const engine::Engine& to = engine::Registry::get().engine(engine_id);
	if (to.id() != engine_id) return;
	claude::HandoffInfo info;
	info.from_engine = from.name();
	info.to_engine = to.name();
	info.title = r->title;
	info.cwd = r->cwd.empty() ? r->repo : r->cwd;
	info.session_id = r->claude_id;
	const std::string summary = claude::handoff_summary(v->session().conversation().blocks(), info);
	const fs::path cwd(info.cwd);
	const std::string agent = r->agent;
	const std::string fresh = new_session(cwd, agent, engine_id);
	if (fresh.empty()) return;
	// drafted, not sent: the user reads it, changes it, sends it
	if (claude::AgentView* nv = view_of(fresh)) nv->set_composer_text(summary);
	else pending_drafts_[fresh] = summary;
	app_.status("{}: a new session in {} with a handoff of the conversation in its composer (not sent).", to.name(), cwd.filename().string());
}

claude::AgentView* ClaudeSessions::open_view(SessionRecord& r, bool start, bool shown) {
	selected_key_ = r.key;
	if (claude::AgentView* v = view_of(r.key); v && v->valid()) {
		if (!shown) return v;
		v->set_background(false);
		v->show();
		v->focus_composer();
		refresh_list();
		return v;
	}
	// a session on a remote whose host is not connected: connect (reconnect) first, then open it
	// there (its folder becomes the workspace: one remote target per window)
	if (const std::optional<remote::Split> at = remote::split_path(fs::path(r.cwd.empty() ? r.repo : r.cwd))) {
		const std::shared_ptr<remote::Host> host = remote::host_by_key(at->target.key());
		if (!host || !host->connected()) {
			const std::string key = r.key;
			const fs::path folder(r.repo.empty() ? r.cwd : r.repo);
			app_.status("Claude: connecting to {} to resume the session\xE2\x80\xA6", at->target.label());
			app_.remote().connect(at->target, [this, key, folder, start, shown] {
				if (!files::same_path(app_.workspace().current_root(), folder)) app_.remote().open_folder(folder);
				if (SessionRecord* again = record(key)) open_view(*again, start, shown);
			});
			return nullptr;
		}
	}
	close_view(r.key);
	if (Live* l = live_of(r.key); l && app_.terminal().alive(l->terminal)) {
		// the TUI holds it: two processes on one session would fight
		app_.terminal().show(l->terminal);
		app_.status("Claude: this session runs in a terminal; stop it there to open it here.");
		return nullptr;
	}
	claude::AgentView::Host host;
	host.record = [this](const std::string& key) { return record(key); };
	host.changed = [this](const std::string& key) {
		if (SessionRecord* rec = record(key)) rec->updated = now_seconds();
		activity_changed();
		// many changes per second while streaming: one save, one list
		save_timer_.start(0.4, false, [this] {
			save();
			refresh_list();
			app_.explorer().refresh_session_rows(); // its activity ("working · 2 agents")
		});
		update_status_bar();
	};
	host.attention = [this](const std::string& key) { attention(key); };
	host.closed = [this](const std::string& key) {
		close_view(key);
		refresh_list();
	};
	host.open_terminal = [this](const std::string& key) { open_in_terminal(key); };
	host.groups_changed = [this](const std::string&) { update_working(); };
	host.review_marks = [this](const std::string& key) {
		std::vector<std::pair<std::string, std::string>> out;
		for (const ReviewMark& m : review_marks(key)) out.emplace_back(m.path, m.note);
		return out;
	};
	host.review_done = [this](const std::string& key, const std::string& path) { review_done(key, path); };
	host.show_builds = [this](const std::string& key) {
		if (builds_) builds_->open(key);
	};
	host.builds_changed = [this](const std::string&) {
		if (builds_) builds_->changed();
	};
	host.save_clip = [this](const std::string& key, int block, const std::string& text) { save_clip(key, block, text); };
	host.show_clips = [this](const std::string& key) { show_clips(key); };
	host.always_allow = [this](const std::string& key, size_t block) { always_allow(key, block); };
	host.continue_in = [this](const std::string& key, const std::string& engine) { continue_in(key, engine); };
	views_.push_back(std::make_unique<claude::AgentView>(app_, std::move(host), r));
	if (zen_) views_.back()->set_zen(true);
	claude::AgentView* v = views_.back().get();
	if (!v->valid()) {
		views_.pop_back();
		app_.status("Claude: cannot build the agent view.");
		return nullptr;
	}
	if (!changes_scope_.empty()) v->set_scope_filter(changes_scope_);
	if (const claude::ClipList* clips = clips_of(r.key)) v->set_clip_count(clips->items().size());
	if (!shown) return v; // a background session (a routine's): not in the panes
	v->show();
	if (start) v->start_now();
	else {
		// a saved session: what was said, then the next message resumes it
		fs::path transcript = r.transcript;
		if (transcript.empty() && !r.claude_id.empty())
			transcript = engine::Registry::get().engine(r.engine.empty() ? std::string("claude") : r.engine).history().transcript(r.cwd.empty() ? fs::path(r.repo) : fs::path(r.cwd), r.claude_id);
		if (!transcript.empty()) v->load_transcript(transcript);
	}
	if (const auto it = pending_drafts_.find(r.key); it != pending_drafts_.end()) {
		v->set_composer_text(it->second);
		pending_drafts_.erase(it);
	}
	v->focus_composer();
	refresh_list();
	return v;
}

void ClaudeSessions::close_view(const std::string& key) {
	std::erase_if(views_, [&](const std::unique_ptr<claude::AgentView>& v) { return v->key() == key; });
	if (SessionRecord* r = record(key)) r->status = Status::Stopped;
	update_status_bar();
}

// Mod+Alt+J: the context's session, else this workspace's (the last one opened), or a new one.
void ClaudeSessions::toggle() {
	if (claude::AgentView* v = context_key_.empty() ? nullptr : view_of(context_key_); v && v->valid()) {
		v->show();
		v->focus_composer();
		return;
	}
	for (auto it = views_.rbegin(); it != views_.rend(); ++it) {
		const SessionRecord* r = record((*it)->key());
		if ((*it)->valid() && r && in_workspace(r->repo, r->cwd)) {
			(*it)->show();
			(*it)->focus_composer();
			return;
		}
	}
	const fs::path& folder = app_.workspace().current_root();
	if (folder.empty()) {
		app_.layout().open_panel(ToolPanel::Claude);
		return;
	}
	new_session(folder);
}

void ClaudeSessions::prompt_in(const fs::path& cwd, const std::string& text) {
	if (cwd.empty()) {
		app_.status("Claude: the item has no folder (scope_paths) to talk about.");
		return;
	}
	// a live tab working in that folder first
	for (auto& v : views_) {
		if (v->valid() && files::same_path(v->session().cwd(), cwd)) {
			v->show();
			v->set_composer_text(text);
			return;
		}
	}
	new_session(cwd);
	if (!records_.empty()) {
		if (claude::AgentView* v = view_of(records_.front().key)) v->set_composer_text(text);
	}
}

void ClaudeSessions::draft_prompt(const std::string& text, const fs::path& cwd) {
	if (claude::AgentView* v = focus_view(); v && v->valid()) {
		v->show();
		v->set_composer_text(text);
		return;
	}
	prompt_in(cwd.empty() ? app_.workspace().current_root() : cwd, text);
}

void ClaudeSessions::set_changes_scope(const std::vector<fs::path>& scope) {
	changes_scope_ = scope;
	for (auto& v : views_) {
		if (v->valid()) v->set_scope_filter(scope);
	}
}

void ClaudeSessions::focus_session(const std::string& claude_id, const fs::path& cwd) {
	for (auto& v : views_) {
		const SessionRecord* r = record(v->key());
		if (v->valid() && r && r->claude_id == claude_id) {
			v->show();
			v->focus_composer();
			return;
		}
	}
	// not open here: resume it from its transcript
	claude::PastSession past;
	past.id = claude_id;
	past.cwd = files::generic(cwd);
	const fs::path transcript = engine::Registry::get().engine("claude").history().transcript(cwd, claude_id);
	std::error_code error;
	if (fs::exists(transcript, error)) past.transcript = files::generic(transcript);
	resume_past(past, false);
}

void ClaudeSessions::resume_claude_session(const std::string& claude_id, const std::string& cwd, const std::string& title) {
	if (claude_id.empty() || cwd.empty()) return;
	claude::PastSession past;
	past.id = claude_id;
	past.cwd = cwd;
	past.title = title;
	past.updated = now_seconds();
	resume_past(past, false);
}

void ClaudeSessions::resume_past(const claude::PastSession& session, bool terminal) {
	std::error_code error;
	if (!files::is_remote(fs::path(session.cwd)) && !fs::is_directory(fs::path(session.cwd), error)) {
		// the folder moved or was deleted: Claude Code resumes in the folder it is started in
		if (!confirm(app_.window(), "Resume Claude session",
			std::format("The folder of this session no longer exists:\n{}\n\nPick another folder to resume it in?", session.cwd)))
			return;
		claude::PastSession moved = session;
		app_.workspace().ask_path(Workspace::Ask::Folder, "Resume the session in", [this, moved](fs::path folder) mutable {
			moved.cwd = files::generic(folder);
			resume_past(moved, false);
		});
		return;
	}
	// the record this editor keeps of it, or a new one
	SessionRecord* r = nullptr;
	for (auto& rec : records_) {
		if (rec.claude_id == session.id) r = &rec;
	}
	if (!r) {
		SessionRecord fresh;
		fresh.key = "h-" + session.id;
		fresh.claude_id = session.id;
		fresh.history = true;
		records_.push_back(std::move(fresh));
		r = &records_.back();
	}
	r->cwd = session.cwd;
	// a remote one keeps the repository it was given (no local look at that host's folders)
	if (!files::is_remote(fs::path(session.cwd))) r->repo = files::generic(claude::find_repo_root(fs::path(session.cwd)));
	else if (r->repo.empty()) r->repo = session.cwd;
	// its name: the first prompt, and the title the picker showed when it is not just made from that
	if (r->prompt.empty()) r->prompt = !session.prompt.empty() ? session.prompt : session.title;
	if (!session.prompt.empty() && !session.title.empty() && session.title != r->custom_title && session.title != claude::derive_title(session.prompt))
		r->auto_title = session.title;
	claude::refresh_title(*r);
	if (!session.transcript.empty()) r->transcript = session.transcript;
	r->updated = std::max(r->updated, session.updated);
	if (!r->started) r->started = session.updated;
	save();
	const std::string key = r->key;
	if (terminal) open_in_terminal(key);
	else switch_to_session(key);
	refresh_list();
}

void ClaudeSessions::stop_selected() {
	SessionRecord* r = selected();
	if (!r) return;
	if (claude::AgentView* v = view_of(r->key)) v->session().stop();
	if (Live* l = live_of(r->key)) {
		app_.terminal().close(l->terminal);
		l->exited = true;
	}
	r->status = Status::Stopped;
	r->updated = now_seconds();
	save();
	refresh_list();
}

void ClaudeSessions::drop_files(const std::vector<fs::path>& paths) {
	for (auto it = views_.rbegin(); it != views_.rend(); ++it) {
		if ((*it)->valid() && (*it)->in_panes()) {
			(*it)->accept_files(paths);
			return;
		}
	}
}

void ClaudeSessions::refit() {
	for (const auto& v : views_) {
		if (v->valid() && v->in_panes()) v->refit();
	}
}

void ClaudeSessions::attention(const std::string& key) {
	activity_changed(); // the inbox counts again
	if (quiet_.count(key)) return; // a routine's session: its routine tells
	const SessionRecord* r = record(key);
	claude::AgentView* v = view_of(key);
	if (!r || !v) return;
	const bool waiting = v->session().state() == claude::AgentSession::State::Waiting || v->session().pending_approvals() > 0;
	const std::string name = claude::shown_title(*r);
	// a question (AskUserQuestion) or a tool to allow; who asks (a subagent / background agent: itself)
	bool question = false;
	std::string asker = v->session().agent();
	std::string tool;
	for (const claude::Block& b : v->session().conversation().blocks()) {
		if (b.kind == claude::Block::Kind::Approval && b.answer == claude::Block::Answer::Pending) {
			question = b.tool_name == claude::kAskTool;
			asker = b.agent.empty() ? v->session().agent() : b.agent;
			tool = b.tool_name;
		}
	}
	// an agent that is no teammate (general-purpose...) speaks as itself, not as the session's
	// orchestrator (which is idle, and was named instead: the prompt looked like its own)
	const std::string asker_name = asker != v->session().agent() && !app_.team().find(asker) ? "Agent " + asker : app_.team().who(asker).name;
	const std::string asks = question ? asker_name + " asks you a question"
									  : std::format("{} asks for your permission{}", asker_name, tool.empty() ? std::string() : " to use " + tool);
	// LIVE AGENTS hears about the editor's own sessions (every engine) even when the plugin does not load
	panels::append_event(v->session().session_id(), files::generic(v->session().cwd()), waiting ? "Notification" : "Stop",
		waiting ? asks : claude::shown_title(*r), v->session().engine_id());
	// in the editor: the teammate's mascot says it, unless that session is the one in front
	if (focus_view() != v) {
		const team::Teammate& who = app_.team().who(waiting ? asker : v->session().agent());
		const std::string key_copy = key;
		app_.toast().show_as(app_.team().texture(who.mascot, who.color), Toast::Kind::Info,
			waiting ? std::format("{} ({})", asks, name) : std::format("{} finished in {}", who.name, name), "Open", [this, key_copy] { open_session(key_copy); }, 8.0);
	}
	if (waiting) app_.status("{} ({})", asks, name);
	else app_.status("Claude ({}) finished", name);
	// a desktop notification only when the editor is not in front; it says what Claude said last
	if (!Rwindow_is_active(app_.window())) {
		std::string said;
		const auto& blocks = v->session().conversation().blocks();
		for (size_t i = blocks.size(); i-- > 0 && said.empty();) {
			if (blocks[i].kind == claude::Block::Kind::User) break;
			if (blocks[i].kind != claude::Block::Kind::Text) continue;
			std::string_view t = blocks[i].text;
			while (!t.empty() && (t.front() == '\n' || t.front() == ' ')) t.remove_prefix(1);
			said = std::string(t.substr(0, t.find('\n')));
		}
		for (char& c : said) {
			if (c == '*' || c == '`') c = ' ';
		}
		if (said.size() > 160) said = claude::middle_ellipsis(said, 160);
		// the teammate who speaks for the session: its emoji and name, its mascot where the system shows a picture
		const team::Teammate& who = app_.team().who(waiting ? asker : v->session().agent());
		notify(std::format("{} {} \xC2\xB7 {}", who.emoji, who.name, name), waiting ? asks : said.empty() ? std::string("Finished") : said,
			app_.team().mascot_png(who));
	}
}

// Claude Code's own sessions of the workspace (~/.claude/projects/<folder>/*.jsonl): at once from
// the sidecar index (claude/session_index: no transcript read), then revalidated on a worker
// (only new or changed transcripts are read, at their head and tail).
void ClaudeSessions::scan_history() {
	if (app_.workspace().roots().empty()) return;
	// each root and its repository (a project of a monorepo) have folders of their own
	std::vector<std::pair<fs::path, fs::path>> dirs; // projects dir, cwd
	auto add = [&](const fs::path& cwd) {
		if (std::none_of(dirs.begin(), dirs.end(), [&](const auto& d) { return files::same_path(d.second, cwd); }))
			dirs.emplace_back(engine::Registry::get().engine("claude").history().sessions_dir(cwd), cwd); // Claude Code's transcripts
	};
	for (const WorkspaceRoot& r : app_.workspace().roots().list()) {
		add(claude::find_repo_root(r.path));
		add(r.path);
	}
	auto collect = [dirs](bool revalidate) {
		auto found = std::make_shared<std::vector<HistoryEntry>>();
		for (const auto& [dir, cwd] : dirs) {
			claude::TranscriptIndex& index = claude::TranscriptIndex::shared();
			const std::vector<claude::TranscriptMeta> metas = revalidate ? index.scan(dir) : index.cached(dir);
			const std::string where = files::generic(cwd), repo = files::generic(claude::find_repo_root(cwd));
			for (const claude::TranscriptMeta& m : metas) {
				HistoryEntry f;
				f.id = m.id;
				f.transcript = m.path;
				f.cwd = where;
				f.repo = repo;
				f.mtime = m.mtime;
				f.title = m.title;
				f.claude_title = !m.custom_title.empty() ? m.custom_title : m.ai_title;
				found->push_back(std::move(f));
			}
		}
		std::sort(found->begin(), found->end(), [](const HistoryEntry& a, const HistoryEntry& b) { return a.mtime > b.mtime; });
		if (found->size() > 60) found->resize(60);
		return found;
	};
	{
		// stage 1: what the index knows, now (the index files are small; no transcript is touched)
		profile::Scope time("sessions.index (cached)");
		apply_history(*collect(false));
		profile::mark("ai sessions listed (index)");
	}
	const int generation = ++history_generation_;
	run_async([this, alive = std::weak_ptr<bool>(alive_), collect, generation] {
		auto found = collect(true);
		post_ui([this, alive, found, generation] {
			const auto a = alive.lock();
			if (!a || !*a || generation != history_generation_) return;
			apply_history(*found);
			profile::mark("ai sessions listed (revalidated)");
		});
	});
}

void ClaudeSessions::apply_history(const std::vector<HistoryEntry>& found) {
	bool changed = false;
	for (const HistoryEntry& f : found) {
		auto it = std::find_if(records_.begin(), records_.end(), [&](const SessionRecord& r) { return r.claude_id == f.id; });
		if (it != records_.end()) {
			const int64_t updated = std::max(it->updated, f.mtime);
			if ((it->prompt.empty() && !f.title.empty()) || (!f.claude_title.empty() && it->claude_seen != f.claude_title) ||
				(it->transcript.empty() && !f.transcript.empty()) || (it->cwd.empty() && !f.cwd.empty()) || updated != it->updated)
				changed = true;
			if (it->prompt.empty()) it->prompt = f.title;
			// Claude Code named it (a newer name than the one last read: what the editor did since stays otherwise)
			if (!f.claude_title.empty() && f.claude_title != it->claude_seen) {
				it->claude_seen = f.claude_title;
				if (f.claude_title != it->custom_title) it->auto_title = f.claude_title;
			}
			claude::refresh_title(*it);
			if (it->transcript.empty()) it->transcript = f.transcript;
			if (it->cwd.empty()) it->cwd = f.cwd;
			it->updated = updated;
			continue;
		}
		SessionRecord r;
		r.key = "h-" + f.id;
		r.repo = f.repo;
		r.cwd = f.cwd;
		r.claude_id = f.id;
		r.prompt = f.title;
		r.auto_title = r.claude_seen = f.claude_title;
		claude::refresh_title(r);
		r.transcript = f.transcript;
		r.started = r.updated = f.mtime;
		r.history = true;
		records_.push_back(std::move(r));
		changed = true;
	}
	if (!changed) return;
	refresh_list();
	app_.explorer().refresh_session_rows();
}

// ---------------------------------------------------------------------------
//  Terminal sessions (the interactive TUI, followed through the hooks)
// ---------------------------------------------------------------------------

ClaudeSessions::Live* ClaudeSessions::live_of(const std::string& key) {
	for (auto& l : live_) {
		if (l.key == key && !l.exited) return &l;
	}
	return nullptr;
}

void ClaudeSessions::open_in_terminal(const std::string& key) {
	SessionRecord* r = record(key);
	if (!r) return;
	if (Live* l = live_of(key); l && app_.terminal().alive(l->terminal)) {
		app_.terminal().show(l->terminal);
		return;
	}
	if (claude::AgentView* v = view_of(key)) {
		// one process per session: the tab lets go of it
		if (r->claude_id.empty()) r->claude_id = v->session().session_id();
		close_view(key);
	}
	if (!claude::prepare_hook_files(dir_)) {
		app_.status("Claude: cannot write the hook files in {}", files::generic(dir_));
		return;
	}
	const fs::path cwd = r->cwd.empty() ? fs::path(r->repo) : fs::path(r->cwd);
	const fs::path status_file = dir_ / "state" / (key + ".status");
	std::error_code error;
	fs::remove(status_file, error);
	const auto argv = claude::launch_argv(claude::settings_path(dir_), r->claude_id);
	std::vector<std::string> env;
	brand::push_env(env, claude::kStatusEnv, files::generic(status_file));
	for (std::string& e : app_.bridge().claude_env(key)) env.push_back(std::move(e)); // Claude's MCP tools reach this window
	const Rid terminal = app_.terminal().open("claude · " + cwd.filename().string(), argv, cwd, env);
	if (terminal == R_INVALID_ID) {
		app_.status("Claude: cannot start Claude Code.");
		return;
	}
	std::erase_if(live_, [&](const Live& l) { return l.key == key; });
	live_.push_back({ key, terminal, status_file });
	r->history = false;
	r->updated = now_seconds();
	poll_timer_.start(0.25, true, [this] { poll(); });
	save();
	refresh_list();
}

void ClaudeSessions::poll() {
	bool any_alive = false, changed = false;
	for (Live& l : live_) {
		if (l.exited) continue;
		SessionRecord* r = record(l.key);
		if (!r) {
			l.exited = true;
			continue;
		}
		std::error_code error;
		const auto mtime = fs::last_write_time(l.status_file, error);
		if (!error) {
			const auto size = fs::file_size(l.status_file, error);
			if (!error && (mtime != l.mtime || size != l.size)) {
				l.mtime = mtime;
				l.size = size;
				std::string text;
				claude::HookPayload payload;
				if (files::read(l.status_file, text) && claude::parse_hook_payload(text, payload)) {
					const Status before = r->status;
					apply(*r, payload);
					changed = true;
					if (r->status == Status::Waiting && before != Status::Waiting && !app_.terminal().showing(l.terminal))
						notify("Claude: " + fs::path(r->repo).filename().string(), r->message.empty() ? "Claude is waiting for your input" : r->message);
				}
			}
		}
		if (!app_.terminal().alive(l.terminal)) {
			l.exited = true;
			r->status = Status::Stopped;
			r->updated = now_seconds();
			changed = true;
			continue;
		}
		any_alive = true;
	}
	if (changed) {
		save();
		refresh_list();
	}
	if (!any_alive) poll_timer_.cancel(); // nothing to watch: no wake-ups
}

void ClaudeSessions::apply(SessionRecord& r, const claude::HookPayload& p) {
	if (!p.session_id.empty()) r.claude_id = p.session_id;
	if (!p.transcript_path.empty()) r.transcript = files::generic(fs::path(p.transcript_path));
	// Claude edited files: open tabs follow the disk, badges follow git
	const bool edits = (p.event == "PostToolUse" && (claude::is_edit_tool(p.tool_name) || p.tool_name == "Bash")) || p.event == "Stop";
	if (edits) {
		app_.docs().reload_changed();
		app_.git().refresh();
		// new files in the tree: one rescan for a burst of tool calls, not one per call
		if (p.tool_name == "Write" || p.tool_name == "Bash") app_.workspace().reindex_soon(2.0);
	}
	Status next;
	if (!claude::event_status(p, next)) return;
	if (next == Status::Waiting && !p.message.empty()) r.message = p.message;
	r.status = next;
	r.updated = now_seconds();
}

void ClaudeSessions::notify(const std::string& title, const std::string& body, const fs::path& image) {
	if (const char* quiet = brand::env("NO_NOTIFY"); quiet && *quiet) return; // tests
	const auto argv = claude::notify_argv(title, body, image);
	run_async([argv] { Process::run(argv, {}); });
}

// ---------------------------------------------------------------------------
//  Panel
// ---------------------------------------------------------------------------

// The status bar counts every running session (one of another project may ask for
// you); the panel counts the open workspace's.
void ClaudeSessions::update_status_bar() {
	int working = 0, waiting = 0, open = 0, paused = 0;
	int64_t paused_until = 0;
	int here_open = 0, here_working = 0, here_waiting = 0;
	auto count = [&](const SessionRecord* r, bool is_working, bool is_waiting) {
		++open;
		working += is_working ? 1 : 0;
		waiting += is_waiting ? 1 : 0;
		if (r && in_workspace(r->repo, r->cwd)) {
			++here_open;
			here_working += is_working ? 1 : 0;
			here_waiting += is_waiting ? 1 : 0;
		}
	};
	std::set<std::string> engines; // the engines of the open sessions: their name in the status bar
	for (const auto& v : views_) {
		if (!v->valid()) continue;
		engines.insert(v->session().engine_id());
		const auto s = v->session().state();
		// a prompt of a background agent waits even while the main agent works
		const bool asks = s == claude::AgentSession::State::Waiting || v->session().pending_approvals() > 0;
		if (v->paused()) {
			++paused;
			if (v->resume_at() > 0 && (paused_until == 0 || v->resume_at() < paused_until)) paused_until = v->resume_at();
		}
		count(record(v->key()), !asks && (s == claude::AgentSession::State::Working || s == claude::AgentSession::State::Starting), asks);
	}
	for (const Live& l : live_) {
		if (l.exited) continue;
		engines.insert("claude"); // a terminal runs Claude Code
		const SessionRecord* r = record(l.key);
		count(r, r && r->status == Status::Working, r && r->status == Status::Waiting);
	}
	// "Codex idle" when the sessions run on one engine, "AI" when on several
	const std::string who = engines.size() > 1 ? std::string("AI") : engine::Registry::get().short_name(engines.empty() ? std::string() : *engines.begin());
	std::string text;
	if (waiting) text = std::format("✦ {} needs you ({})", who, waiting);
	else if (working) text = std::format("✦ {} working{}", who, working > 1 ? std::format(" ({})", working) : "");
	else if (paused) text = paused_until > 0 ? std::format("\xE2\x8F\xB8 {} paused until {}", who, claude::clock_label(paused_until, now_seconds()))
										   : std::format("\xE2\x8F\xB8 {} paused (usage limit)", who);
	else if (open) text = std::format("✦ {} idle", who);
	app_.status_bar().set_claude(text);
	if (summary_ != R_INVALID_ID) {
		const int other = open - here_open;
		std::string summary = std::format("{} open · {} working · {} waiting", here_open, here_working, here_waiting);
		if (other > 0) summary += std::format(" · {} in other projects", other);
		set_text(summary_, records_.empty() ? std::format("No session yet: New starts {} in this folder.", engine::Registry::get().engine().name()) : summary);
	}
}

void ClaudeSessions::refresh_list() {
	update_status_bar();
	update_working(); // the status dots of the explorer's "Claude" group
	if (list_ == R_INVALID_ID) return;
	if (claude::InlineRename::shared().active()) return; // a name being edited in a row: after it
	Rwidget_clear_children(list_);
	row_bindings_.clear();
	row_of_.clear();
	std::vector<SessionRecord*> shown;
	for (auto& r : records_) {
		if (in_workspace(r.repo, r.cwd)) shown.push_back(&r);
	}
	auto running = [this](const SessionRecord* r) {
		const claude::AgentView* v = view_of(r->key);
		return (v && v->valid()) || live_of(r->key) != nullptr;
	};
	// open first, then the most recent
	std::stable_sort(shown.begin(), shown.end(), [&](SessionRecord* a, SessionRecord* b) {
		const bool la = running(a), lb = running(b);
		if (la != lb) return la;
		return a->updated > b->updated;
	});
	for (SessionRecord* r : shown) {
		const bool open = running(r);
		const char* dot_class = !open ? (r->history ? "t-violet" : "dim")
						: r->status == Status::Working ? "t-emerald" : r->status == Status::Waiting ? "t-amber" : "t-cyan";
		const std::string state = open ? (r->status == Status::Working ? "working" : r->status == Status::Waiting ? "needs you" : "open")
									   : (r->history ? "history" : "saved");
		const std::string title = claude::shown_title(*r);
		// under it: "project · branch · state · when"
		const std::string detail = session_line(r->key, std::format("{} \xC2\xB7 {}", state, ago(r->updated)));
		// a session on a remote: its host, as a badge (resuming it connects there)
		std::string badge;
		if (const std::optional<remote::Split> at = remote::split_path(fs::path(r->cwd.empty() ? r->repo : r->cwd))) {
			badge = std::format(R"(<Border Class="chip-cyan" Padding="6,0" Slot.VAlign="Center"><Label Class="t-cyan" FontSize="10" Wrap="false">{}</Label></Border>)",
				xml_escape(at->target.label()));
		}
		const std::string xml = std::format(
			R"(<Button Style="Flat" Class="{}"><HBox Spacing="8" Slot.Padding="2,2">
				<Label Class="{}" Slot.VAlign="Center" FontSize="14">●</Label>
				<VBox Slot.Fill="1"><HBox Spacing="6"><Label Name="session.title" FontSize="12" Slot.Fill="1">{}</Label>{}</HBox><Label Class="dim">{}</Label></VBox>
			</HBox></Button>)",
			r->key == selected_key_ ? "active" : "", dot_class, xml_escape(title), badge, xml_escape(detail));
		const Rid row = Rwidget_create_from_xml(xml.c_str(), xml.size());
		if (row == R_INVALID_ID) continue;
		Rwidget_add_child(list_, row);
		row_bindings_.push_back({ this, r->key });
		Rbutton_set_clicked_callback(row, &ClaudeSessions::on_row_clicked, &row_bindings_.back());
		Rwidget_set_event_callback(row, &ClaudeSessions::on_row_event, &row_bindings_.back());
		row_of_[r->key] = row;
		const std::string tip = (r->cwd.empty() ? r->repo : r->cwd) + (r->claude_id.empty() ? "" : "\nsession " + r->claude_id) +
			"\nclick: open · double-click / F2: rename · right click: more";
		Rwidget_set_tooltip(row, tip.c_str());
	}
}

// a row of the list: double-click or F2 renames it in place, a right click opens its menu
int ClaudeSessions::on_row_event(Rid row, const REvent* event, void* user_data) {
	auto* b = static_cast<Binding*>(user_data);
	ClaudeSessions* self = b->self;
	const std::string key = b->key;
	const bool rename = (event->type == R_EVENT_MOUSE_DOWN && event->button == R_MOUSE_LEFT && event->clicks == 2) ||
		(event->type == R_EVENT_KEY_DOWN && event->key == R_KEY_F2 && event->modifiers == 0);
	(void)row;
	auto label = [self, key] {
		const auto it = self->row_of_.find(key);
		return it == self->row_of_.end() || !Rwidget_is_valid(it->second) ? R_INVALID_ID : find_widget(it->second, "session.title");
	};
	if (rename) {
		self->rename_inline(key, label);
		return R_TRUE;
	}
	if (event->type == R_EVENT_MOUSE_DOWN && event->button == R_MOUSE_RIGHT) {
		self->session_menu(key, event->x, event->y, [self, key, label] { self->rename_inline(key, label); });
		return R_TRUE;
	}
	return R_FALSE;
}

void ClaudeSessions::on_row_clicked(Rid, void* user_data) {
	auto* b = static_cast<Binding*>(user_data);
	ClaudeSessions* self = b->self;
	const std::string key = b->key; // the rows are rebuilt
	self->selected_key_ = key;
	post_ui([self, key] {
		if (SessionRecord* r = self->record(key)) self->open_view(*r, false);
	});
}

// ---------------------------------------------------------------------------
//  Sending files to a session
// ---------------------------------------------------------------------------

void ClaudeSessions::send_paths(std::vector<fs::path> paths) {
	if (paths.empty()) return;
	std::vector<std::string> keys;
	for (const auto& v : views_) {
		const SessionRecord* r = record(v->key());
		if (v->valid() && r && in_workspace(r->repo, r->cwd)) keys.push_back(v->key());
	}
	if (keys.empty()) {
		// none open: a new session where the first path is, with the mention ready
		const int root = app_.workspace().roots().root_of(paths.front());
		const fs::path& folder = root >= 0 ? app_.workspace().roots().list()[static_cast<size_t>(root)].path : app_.workspace().current_root();
		if (folder.empty()) {
			app_.status("Claude: open a folder first.");
			return;
		}
		new_session(folder);
		if (!views_.empty()) send_to(views_.back()->key(), paths);
		return;
	}
	if (keys.size() == 1) {
		send_to(keys.front(), paths);
		return;
	}
	// several (monorepo: one per project): which one
	send_pending_ = std::move(paths);
	send_keys_ = std::move(keys);
	if (send_menu_ != R_INVALID_ID) Rwidget_destroy(send_menu_);
	send_menu_ = Rwidget_create(R_WIDGET_MENU);
	for (size_t i = 0; i < send_keys_.size(); ++i) {
		const SessionRecord* r = record(send_keys_[i]);
		if (!r) continue;
		const std::string title = claude::middle_ellipsis(claude::shown_title(*r), 48);
		const std::string where = fs::path(r->cwd.empty() ? r->repo : r->cwd).filename().string();
		const std::string text = std::format("{}  ·  {}", where, title);
		const Rid item = Rmenu_add_item(send_menu_, text.c_str());
		Rmenu_item_set_clicked_callback(item, &ClaudeSessions::on_send_clicked, this);
		Rwidget_set_user_handle(item, reinterpret_cast<void*>(static_cast<uintptr_t>(i + 1)));
	}
	int width = 0, height = 0;
	Rwindow_get_size(app_.window(), &width, &height);
	Rmenu_open(send_menu_, app_.window(), static_cast<float>(width) * 0.5f - 220.0f, 120.0f);
	app_.status("Send to which Claude session?");
}

void ClaudeSessions::on_send_clicked(Rid item, void* user_data) {
	auto* self = static_cast<ClaudeSessions*>(user_data);
	const auto index = reinterpret_cast<uintptr_t>(Rwidget_get_user_handle(item));
	if (index == 0 || index > self->send_keys_.size()) return;
	const std::string key = self->send_keys_[index - 1];
	auto paths = std::move(self->send_pending_);
	self->send_pending_.clear();
	// the menu closes after this: focus the composer on the next frame
	post_ui([self, key, paths = std::move(paths)] { self->send_to(key, paths); });
}

claude::AgentView* ClaudeSessions::draft_target() {
	claude::AgentView* v = context_key_.empty() ? nullptr : view_of(context_key_);
	if (!v) {
		for (const auto& view : views_) {
			const SessionRecord* r = record(view->key());
			if (view->valid() && r && in_workspace(r->repo, r->cwd)) {
				v = view.get();
				break;
			}
		}
	}
	return v;
}

bool ClaudeSessions::draft(const std::string& text) {
	claude::AgentView* v = draft_target();
	if (!v) return false;
	v->show();
	v->insert_mention(text);
	app_.status("A request is in the Claude composer: check it and press Enter.");
	return true;
}

void ClaudeSessions::send_to(const std::string& key, const std::vector<fs::path>& paths) {
	claude::AgentView* v = view_of(key);
	const SessionRecord* r = record(key);
	if (!v || !r) {
		app_.status("That Claude session was closed.");
		return;
	}
	// "@src/app/main.cpp @docs/ ": Claude Code reads mentions relative to where it runs
	const fs::path cwd = v->session().cwd();
	std::string text;
	for (const fs::path& path : paths) {
		std::string rel = files::relative_to(path, cwd);
		if (rel.empty() || rel.starts_with("..")) rel = files::generic(path); // outside its folder
		std::error_code error;
		if (fs::is_directory(path, error) && !rel.ends_with('/')) rel += '/';
		if (rel.find(' ') != std::string::npos) rel = '"' + rel + '"';
		text += '@' + rel + ' ';
	}
	v->show();
	v->insert_mention(text);
	app_.status("Added {} to the Claude composer", paths.size() == 1 ? paths.front().filename().string() : std::format("{} items", paths.size()));
}

// ---------------------------------------------------------------------------
//  What the sessions work in (the explorer's "Claude" group)
// ---------------------------------------------------------------------------

void ClaudeSessions::update_working() {
	auto_add_places();
	std::vector<WorkingProject> out;
	WorkingProject outside;
	outside.name = "Outside git";
	auto busier = [](Status a, Status b) {
		auto rank = [](Status s) { return s == Status::Waiting ? 2 : s == Status::Working ? 1 : 0; };
		return rank(a) >= rank(b) ? a : b;
	};
	// newest sessions first
	std::vector<std::pair<int64_t, claude::AgentView*>> order;
	for (const auto& v : views_) {
		const SessionRecord* r = record(v->key());
		if (!r) continue;
		// a session's workspace: that session's places only (another session's work is in its own)
		if (!context_key_.empty()) {
			if (v->key() == context_key_) order.emplace_back(r->updated, v.get());
			continue;
		}
		// a folder's workspace: its sessions, and any session open in a tab (resumed from another project)
		if (in_workspace(r->repo, r->cwd) || v->in_panes()) order.emplace_back(r->updated, v.get());
	}
	std::stable_sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
	for (const auto& [updated, v] : order) {
		const SessionRecord* r = record(v->key());
		const Status status = r ? r->status : Status::Stopped;
		const auto& groups = v->groups();
		for (size_t gi = 0; gi < groups.size(); ++gi) {
			const auto& g = groups[gi];
			// the session's own repository: shown there when it is a folder of the workspace
			if (g.root.empty()) {
				for (const claude::ReviewFile& f : g.files) {
					const fs::path p(f.path);
					if (std::none_of(outside.outside.begin(), outside.outside.end(), [&](const fs::path& o) { return files::same_path(o, p); }))
						outside.outside.push_back(p);
				}
				outside.status = busier(outside.status, status);
				if (outside.session.empty()) {
					outside.session = v->key();
					outside.group = gi;
				}
				continue;
			}
			// everything the session touches is listed, inside the workspace's folders too: this
			// section is what to review of the sessions (the explorer shows the folders themselves)
			auto it = std::find_if(out.begin(), out.end(), [&](const WorkingProject& w) { return files::same_path(w.root, g.root); });
			if (it == out.end()) {
				WorkingProject w;
				w.root = g.root;
				w.name = g.name;
				w.branch = g.branch;
				w.repo = g.repo.empty() ? g.name : g.repo;
				w.head = g.head;
				w.base_label = g.base_label;
				w.worktree = g.worktree;
				w.session = v->key();
				w.group = gi;
				out.push_back(std::move(w));
				it = out.end() - 1;
			}
			it->status = busier(it->status, status);
			// counts of the newest session that saw it
			if (it->session == v->key()) {
				it->changed = static_cast<int>(g.files.size());
				it->added = it->removed = 0;
				for (const claude::ReviewFile& f : g.files) {
					it->added += std::max(0, f.added);
					it->removed += std::max(0, f.removed);
				}
				const auto [reviewed, listed] = v->reviewed_of(gi);
				it->reviewed = reviewed;
				it->listed = listed;
				// TOUCHED: the files, with Claude's review requests (mark_for_review)
				it->files.clear();
				for (const claude::ReviewFile& f : g.files) {
					WorkingProject::File file;
					file.path = f.path;
					file.status = f.status;
					file.added = f.added;
					file.removed = f.removed;
					file.reviewed = v->file_reviewed(gi, f);
					file.by_claude = f.claude_edits > 0;
					it->files.push_back(std::move(file));
				}
				const std::string root = files::generic(g.root);
				for (const ReviewMark& m : reviews_of(v->key())) {
					if (m.path.size() <= root.size() || m.path.compare(0, root.size(), root) != 0 || m.path[root.size()] != '/') continue;
					const std::string rel = m.path.substr(root.size() + 1);
					auto f = std::find_if(it->files.begin(), it->files.end(), [&](const WorkingProject::File& x) { return x.path == rel; });
					if (f == it->files.end()) {
						WorkingProject::File file;
						file.path = rel;
						file.status = ' '; // no change git sees: asked for review anyway
						it->files.push_back(std::move(file));
						f = it->files.end() - 1;
					}
					f->review_requested = true;
					f->note = m.note;
				}
			}
		}
	}
	// Claude's review requests outside every place: under "Outside git"
	for (const auto& [updated, v] : order) {
		for (const ReviewMark& m : reviews_of(v->key())) {
			const bool placed = std::any_of(out.begin(), out.end(), [&](const WorkingProject& w) {
				const std::string root = files::generic(w.root);
				return m.path.size() > root.size() && m.path.compare(0, root.size(), root) == 0 && m.path[root.size()] == '/';
			});
			if (!placed && std::none_of(outside.outside.begin(), outside.outside.end(), [&](const fs::path& o) { return files::same_path(o, m.path); }))
				outside.outside.emplace_back(m.path);
			if (!placed && outside.session.empty()) outside.session = v->key();
		}
	}
	if (!outside.outside.empty()) {
		outside.changed = static_cast<int>(outside.outside.size());
		for (const fs::path& p : outside.outside) {
			WorkingProject::File file;
			file.path = files::generic(p);
			file.status = 'M';
			for (const auto& [updated, v] : order) {
				for (const ReviewMark& m : reviews_of(v->key())) {
					if (files::same_path(m.path, p)) {
						file.review_requested = true;
						file.note = m.note;
					}
				}
			}
			outside.files.push_back(std::move(file));
		}
		out.push_back(std::move(outside));
	}
	// Claude's requests first, then what it edited, then the rest
	for (WorkingProject& w : out) {
		std::stable_sort(w.files.begin(), w.files.end(), [](const WorkingProject::File& a, const WorkingProject::File& b) {
			const int ra = a.review_requested ? 2 : a.by_claude ? 1 : 0, rb = b.review_requested ? 2 : b.by_claude ? 1 : 0;
			return ra > rb;
		});
	}
	// nothing new (the list refreshes many times a second while a session streams)
	auto same = [](const WorkingProject& a, const WorkingProject& b) {
		return a.root == b.root && a.name == b.name && a.branch == b.branch && a.worktree == b.worktree && a.added == b.added &&
			a.repo == b.repo && a.head == b.head && a.base_label == b.base_label && a.reviewed == b.reviewed && a.listed == b.listed &&
			a.removed == b.removed && a.changed == b.changed && a.status == b.status && a.session == b.session && a.group == b.group &&
			a.outside == b.outside &&
			std::equal(a.files.begin(), a.files.end(), b.files.begin(), b.files.end(), [](const WorkingProject::File& x, const WorkingProject::File& y) {
				return x.path == y.path && x.status == y.status && x.added == y.added && x.removed == y.removed && x.reviewed == y.reviewed &&
					x.by_claude == y.by_claude && x.review_requested == y.review_requested && x.note == y.note;
			});
	};
	if (out.size() == working_.size() && std::equal(out.begin(), out.end(), working_.begin(), same)) return;
	working_ = std::move(out);
	std::vector<fs::path> extra;
	for (const WorkingProject& w : working_) {
		if (!w.root.empty()) extra.push_back(w.root);
	}
	app_.workspace().set_claude_roots(std::move(extra));
	app_.explorer().refresh_claude();
	restore_place();
}

namespace {
// PLACES' choice per session / workspace: <config>/place-scope.json {"<owner>": "<folder>"}
fs::path place_scope_file() { return files::config_dir() / "place-scope.json"; }

Json read_place_scopes() {
	std::string text;
	if (files::read(place_scope_file(), text)) {
		if (auto v = Json::parse(text); v && v->is_object()) return std::move(*v);
	}
	return Json::object();
}
} // namespace

std::string ClaudeSessions::scope_owner() const {
	if (!context_key_.empty()) return "session:" + context_key_;
	return "workspace:" + files::generic(app_.workspace().key());
}

void ClaudeSessions::apply_place(const fs::path& root, bool outside, bool save) {
	selected_place_ = root;
	selected_outside_ = outside;
	for (auto& v : views_) {
		if (v->valid()) v->select_place(selected_place_, selected_outside_);
	}
	// the tree, quick open and search in files follow the place ("Outside git": everything)
	app_.workspace().set_place_scope(outside ? fs::path() : root);
	if (save && !app_.workspace().roots().empty()) {
		Json all = read_place_scopes();
		all.set(scope_owner(), Json(files::generic(outside ? fs::path() : root)));
		files::write(place_scope_file(), all.dump() + "\n");
	}
	app_.explorer().rebuild();
}

void ClaudeSessions::select_place(const WorkingProject& project) {
	apply_place(project.root, project.root.empty(), true);
	// the tab of the session that works there comes forward, with its Changes on that place
	if (claude::AgentView* v = view_of(project.session); v && v->valid()) v->show();
}

void ClaudeSessions::select_all_places() { apply_place({}, false, true); }

std::string ClaudeSessions::all_places_label() {
	if (const SessionRecord* r = context_key_.empty() ? nullptr : record(context_key_)) {
		const fs::path where = r->cwd.empty() ? fs::path(r->repo) : fs::path(r->cwd);
		if (!where.filename().empty()) return where.filename().string();
	}
	return app_.workspace().display_name();
}

// the place chosen last time in this session / workspace, once its places are known
void ClaudeSessions::restore_place() {
	const std::string owner = scope_owner();
	if (owner == scope_restored_for_ || working_.empty()) return;
	scope_restored_for_ = owner;
	const std::string saved = read_place_scopes()[owner].as_string();
	if (saved.empty()) {
		if (!selected_place_.empty()) apply_place({}, false, false);
		return;
	}
	for (const WorkingProject& w : working_) {
		if (!w.root.empty() && files::same_path(w.root, fs::path(saved))) {
			apply_place(w.root, false, false);
			return;
		}
	}
}

std::vector<ClaudeSessions::SessionRow> ClaudeSessions::explorer_sessions(size_t max) const {
	std::vector<SessionRow> rows;
	std::vector<std::pair<const SessionRecord*, bool>> shown;
	for (const auto& r : records_) {
		const claude::AgentView* v = nullptr;
		for (const auto& view : views_) {
			if (view->key() == r.key) v = view.get();
		}
		const bool live = std::any_of(live_.begin(), live_.end(), [&](const Live& l) { return l.key == r.key && !l.exited; });
		// a session as the context: the others running in the background are listed too (to switch to)
		const bool open = (v && v->valid() && (v->in_panes() || !context_key_.empty())) || live;
		if (open || in_workspace(r.repo, r.cwd)) shown.emplace_back(&r, open);
	}
	std::stable_sort(shown.begin(), shown.end(), [this](const auto& a, const auto& b) {
		const bool ca = a.first->key == context_key_, cb = b.first->key == context_key_;
		if (ca != cb) return ca; // the context's session first
		if (a.second != b.second) return a.second;
		return a.first->updated > b.first->updated;
	});
	for (const auto& [r, open] : shown) {
		if (rows.size() >= max) break;
		SessionRow row;
		row.key = r->key;
		row.title = claude::shown_title(*r);
		const fs::path where = r->cwd.empty() ? fs::path(r->repo) : fs::path(r->cwd);
		row.folder = where.filename().string();
		if (const std::optional<remote::Split> at = remote::split_path(where)) row.host = at->target.label(); // a remote session's host
		row.status = r->status;
		row.open = open;
		for (const auto& view : views_) {
			if (view->key() == r->key && view->valid()) {
				row.activity = view->activity_summary();
				row.busy = view->busy();
			}
		}
		rows.push_back(std::move(row));
	}
	return rows;
}

claude::AgentView* ClaudeSessions::focus_view() {
	if (!context_key_.empty())
		if (claude::AgentView* v = view_of(context_key_)) return v;
	return selected_key_.empty() ? nullptr : view_of(selected_key_);
}

void ClaudeSessions::open_session(const std::string& key) {
	selected_key_ = key;
	switch_to_session(key);
}

void ClaudeSessions::ensure_picker() {
	if (picker_) return;
	claude::ResumePicker::Host host;
	host.records = [this] { return records_; };
	host.live_status = [this](const std::string& id) {
		for (const auto& r : records_) {
			if (r.claude_id == id && (view_of(r.key) || live_of(r.key))) return r.status;
		}
		return Status::Stopped;
	};
	host.resume = [this](const claude::PastSession& session, bool terminal) { resume_past(session, terminal); };
	host.new_session = [this] { choose_new_session(); };
	host.open_folder = [this] { app_.workspace().choose_folder(); };
	host.clone = [this] { app_.clone_sheet().open(); };
	host.back_to_project = [this] { app_.commands().run("context.back_to_project"); };
	picker_ = std::make_unique<claude::ResumePicker>(app_, std::move(host));
}

void ClaudeSessions::show_start_screen() {
	ensure_picker();
	picker_->open();
	app_.status("Pick a Claude session, or start one · Esc: an empty editor (Mod+Shift+R sessions, Mod+Shift+K open folder)");
}

void ClaudeSessions::choose_new_session(const std::string& engine_id) {
	// the current file's folder first, then where recent sessions ran, then the workspace's folders
	std::vector<fs::path> candidates;
	if (app_.workspace().has_folder()) candidates.push_back(app_.workspace().current_root());
	std::vector<const SessionRecord*> recent;
	for (const SessionRecord& r : records_) recent.push_back(&r);
	std::stable_sort(recent.begin(), recent.end(), [](const SessionRecord* a, const SessionRecord* b) { return a->updated > b->updated; });
	for (const SessionRecord* r : recent) {
		if (!r->cwd.empty()) candidates.emplace_back(r->cwd);
		if (!r->repo.empty()) candidates.emplace_back(r->repo);
	}
	// where the sessions of Claude Code's history ran (read in the background since startup)
	ensure_picker();
	for (const fs::path& f : picker_->recent_folders()) candidates.push_back(f);
	for (const WorkspaceRoot& root : app_.workspace().roots().list()) candidates.push_back(root.path);
	// never the home folder or a drive's root
	const std::string home = files::generic(files::home());
	std::erase_if(candidates, [&](const fs::path& c) {
		const std::string g = files::generic(c);
		return claude::same_folder(g, home) || c == c.root_path() || (g.size() <= 3 && g.find(':') != std::string::npos);
	});
	if (!folder_picker_) folder_picker_ = std::make_unique<claude::FolderPicker>(app_);
	folder_picker_->open(std::move(candidates), engine_id, [this](fs::path folder, std::string engine) { new_session(folder, "maestro", engine); });
}

void ClaudeSessions::switch_to_session(const std::string& key, bool start) {
	SessionRecord* r = record(key);
	if (!r) return;
	selected_key_ = key;
	const fs::path cwd = r->cwd.empty() ? fs::path(r->repo) : fs::path(r->cwd);
	// what it touched: its open tab's change groups, and the places saved last time
	std::vector<fs::path> touched;
	if (claude::AgentView* v = view_of(key)) {
		for (const auto& g : v->groups()) {
			if (!g.root.empty()) touched.push_back(g.root);
		}
	}
	const fs::path file = claude::session_workspace_file(key);
	// the saved places the user added; those the editor added come back when the session works there
	// (its changes, read again, add them); an older session's list is rebuilt that way once
	const std::optional<std::vector<fs::path>> auto_added = claude::load_auto(key);
	if (const auto saved = WorkspaceFile::load(file)) {
		const std::vector<fs::path> kept = claude::kept_saved_places(saved->folders, auto_added);
		touched.insert(touched.end(), kept.begin(), kept.end());
	}
	if (!auto_added) claude::save_auto(key, {});
	const std::vector<fs::path> removed = claude::load_removed(key);
	const int generation = ++switch_generation_;
	const fs::path home = files::home();
	// the place lookups run git: off the UI thread
	run_async([this, alive = std::weak_ptr<bool>(alive_), key, start, cwd, touched, removed, file, home, generation] {
		auto places = std::make_shared<std::vector<fs::path>>(claude::session_places(cwd, touched, removed, home));
		post_ui([this, alive, key, start, file, places, generation] {
			const auto a = alive.lock();
			if (!a || !*a || generation != switch_generation_) return;
			SessionRecord* rec = record(key);
			if (!rec) return;
			if (places->empty()) {
				// nothing to show as its folders (its folder is gone): just the conversation
				app_.status("Claude: this session has no folder left to open; showing its conversation only.");
				open_view(*rec, start);
				return;
			}
			// the session's workspace file: written when its places changed
			WorkspaceFile ws;
			ws.folders = *places;
			ws.names.assign(places->size(), std::string());
			const auto old = WorkspaceFile::load(file);
			const bool same = old && old->folders.size() == ws.folders.size() &&
				std::equal(old->folders.begin(), old->folders.end(), ws.folders.begin(),
					[](const fs::path& x, const fs::path& y) { return files::same_path(x, y); });
			if (!same) {
				std::error_code error;
				fs::create_directories(file.parent_path(), error);
				ws.save(file);
			}
			context_key_ = key;
			app_.workspace().open_workspace_file(file);
			// the header: the session, not its folders
			app_.workspace().set_context_label("\xE2\x9C\xA6 " + claude::middle_ellipsis(claude::shown_title(*rec), 48));
			open_view(*rec, start);
		});
	});
}

// The context's session touched a place that is not one of its folders yet: it joins (unless
// the user removed it from the session before). Places already passed place_rule (the groups).
void ClaudeSessions::auto_add_places() {
	if (context_key_.empty() || adding_places_) return;
	claude::AgentView* v = view_of(context_key_);
	if (!v) return;
	const Workspace& ws = app_.workspace();
	// only into that session's own workspace: while one session's workspace gives way to
	// another's, the open one is still the previous session's (its places joined it before)
	if (!files::same_path(ws.file(), claude::session_workspace_file(context_key_))) return;
	const std::vector<fs::path> removed = claude::load_removed(context_key_);
	std::vector<fs::path> join;
	for (const auto& g : v->groups()) {
		if (g.root.empty()) continue;
		const bool in = std::any_of(ws.roots().list().begin(), ws.roots().list().end(), [&](const WorkspaceRoot& r) { return files::same_path(r.path, g.root); });
		const bool out = std::any_of(removed.begin(), removed.end(), [&](const fs::path& r) { return files::same_path(r, g.root); });
		const bool listed = std::any_of(join.begin(), join.end(), [&](const fs::path& j) { return files::same_path(j, g.root); });
		if (!in && !out && !listed) join.push_back(g.root);
	}
	if (join.empty()) return;
	adding_places_ = true;
	const size_t added = app_.workspace().add_folders(join);
	adding_places_ = false;
	// remembered as the editor's: they leave the session when it no longer works there
	if (added) {
		std::vector<fs::path> list = claude::load_auto(context_key_).value_or(std::vector<fs::path>{});
		for (const fs::path& p : join) {
			if (std::none_of(list.begin(), list.end(), [&](const fs::path& a) { return files::same_path(a, p); })) list.push_back(p);
		}
		claude::save_auto(context_key_, list);
	}
	if (added) app_.status("Session: {} new place{} joined the explorer ({}).", added, added == 1 ? "" : "s", join.front().filename().string());
}

void ClaudeSessions::diff_project(const WorkingProject& project) {
	if (claude::AgentView* v = view_of(project.session)) v->diff_group(project.group);
}

void ClaudeSessions::keep_project(const WorkingProject& project) {
	if (project.root.empty()) return;
	app_.workspace().add_folder(project.root); // a folder of the workspace: out of the group
	update_working();
}

void ClaudeSessions::remove_worktree(const WorkingProject& project) {
	if (!project.worktree || project.root.empty()) return;
	if (!confirm(app_.window(), "Remove Worktree", "Remove the worktree " + files::generic(project.root) +
		" (git worktree remove)? Uncommitted changes there make git refuse.")) return;
	const fs::path root = project.root;
	std::weak_ptr<bool> alive = alive_;
	app_.status("Removing worktree {}...", root.filename().string());
	run_async([this, alive, root] {
		const ProcessResult r = Process::run({ "git", "worktree", "remove", files::generic(root) }, root.parent_path());
		post_ui([this, alive, root, r] {
			const auto a = alive.lock();
			if (!a || !*a) return;
			if (r.exit_code != 0) {
				app_.status("git worktree remove: {}", r.err.empty() ? std::string("failed") : r.err.substr(0, r.err.find('\n')));
				return;
			}
			app_.status("Removed worktree {}", root.filename().string());
			working_.erase(std::remove_if(working_.begin(), working_.end(), [&](const WorkingProject& w) { return files::same_path(w.root, root); }), working_.end());
			std::vector<fs::path> extra;
			for (const WorkingProject& w : working_) {
				if (!w.root.empty()) extra.push_back(w.root);
			}
			app_.workspace().set_claude_roots(std::move(extra));
			app_.explorer().refresh_claude();
		});
	});
}

// ---------------------------------------------------------------------------
//  What Claude reports through the editor's MCP tools
// ---------------------------------------------------------------------------

namespace {
fs::path review_file(const std::string& key) {
	fs::path f = claude::session_workspace_file(key);
	f.replace_extension(".review.json");
	return f;
}
} // namespace

std::string ClaudeSessions::resolve_session(const std::string& key, const fs::path& cwd) const {
	for (const auto& r : records_) {
		if (!key.empty() && r.key == key) return r.key;
	}
	// a Claude started outside the editor: the newest session whose folder holds its folder
	if (!cwd.empty()) {
		const SessionRecord* best = nullptr;
		size_t best_len = 0;
		const std::string c = files::generic(cwd);
		for (const auto& r : records_) {
			for (const std::string& folder : { r.cwd, r.repo }) {
				if (folder.empty()) continue;
				const std::string f = files::generic(fs::path(folder));
				const bool inside = claude::same_folder(c, f) || (c.size() > f.size() && c.compare(0, f.size(), f) == 0 && c[f.size()] == '/');
				if (inside && (f.size() > best_len || (f.size() == best_len && best && r.updated > best->updated))) {
					best = &r;
					best_len = f.size();
				}
			}
		}
		if (best) return best->key;
	}
	return context_key_;
}

// ---------------------------------------------------------------------------
//  Session names: the user's, else the engine's, else one from the first prompt
// ---------------------------------------------------------------------------

void ClaudeSessions::rename_session(const std::string& key, const std::string& title) {
	SessionRecord* r = record(key);
	if (!r) return;
	const std::string name = claude::clean_title(title);
	if (name == r->custom_title) return titles_changed(key);
	const std::string old = r->custom_title;
	r->custom_title = name;
	if (name.empty()) {
		// back to the automatic title (the engine's, else the first prompt's). Claude Code keeps
		// the last name it was given (it takes no empty one): the editor no longer shows it.
		if (r->auto_title == old) r->auto_title.clear();
		app_.status("Session title: automatic");
	} else if (claude::AgentView* v = view_of(key); v && v->session().rename(name)) {
		r->claude_seen = name; // Claude Code has it (its transcript's custom-title): not news when read back
		app_.status("Session renamed: {}", name);
	} else {
		app_.status("Session renamed: {}", name); // kept by the editor (sent to Claude Code when it runs)
	}
	claude::refresh_title(*r);
	save();
	titles_changed(key);
}

void ClaudeSessions::regenerate_title(const std::string& key) {
	SessionRecord* r = record(key);
	if (!r) return;
	claude::AgentView* v = view_of(key);
	if (r->prompt.empty() && v) r->prompt = v->session().conversation().first_prompt();
	r->custom_title.clear();
	r->auto_title.clear();
	// what it is about: its first prompt, and the last one when the work moved on
	std::string about = r->prompt;
	if (v) {
		const std::string last = v->session().last_request();
		if (!last.empty() && last != r->prompt) about += "\n\n" + last.substr(0, 2000);
	}
	const bool asked = v && !about.empty() && v->session().generate_title(about, false);
	claude::refresh_title(*r);
	save();
	titles_changed(key);
	if (asked) app_.status("Asking {} for a title...", engine::Registry::get().engine(v->session().engine_id()).name());
	else app_.status("Session title: from its first prompt");
}

void ClaudeSessions::engine_titled(const std::string& key, const std::string& title, const std::string& source) {
	SessionRecord* r = record(key);
	const std::string name = claude::clean_title(title);
	if (!r || name.empty()) return;
	if (source == "custom") {
		// a name Claude Code keeps (given here, or by /rename in another process); one the user took
		// back here (no name now, the same one as last seen) stays away
		if (r->custom_title.empty() && name == r->claude_seen) return;
		r->claude_seen = name;
		if (name == r->custom_title) return;
		r->custom_title = name;
	} else {
		if (source == "ai" && r->custom_title.empty() && r->engine.empty()) r->claude_seen = name;
		if (name == r->auto_title) return;
		r->auto_title = name;
	}
	const std::string before = r->title;
	claude::refresh_title(*r);
	save();
	if (r->title != before) titles_changed(key);
}

std::string ClaudeSessions::session_line(const std::string& key, const std::string& time) const {
	const SessionRecord* r = nullptr;
	for (const auto& rec : records_) {
		if (rec.key == key) r = &rec;
	}
	if (!r) return time;
	const std::string where = r->cwd.empty() ? r->repo : r->cwd;
	std::string project = fs::path(r->repo.empty() ? where : r->repo).filename().string();
	// a project of a monorepo: its folder too ("app › web")
	if (!r->cwd.empty() && !r->repo.empty() && !files::same_path(fs::path(r->cwd), fs::path(r->repo))) {
		const std::string rel = files::relative_to(fs::path(r->cwd), fs::path(r->repo));
		if (!rel.empty() && !rel.starts_with("..") && !rel.starts_with("/")) project += " \xE2\x80\xBA " + rel;
	}
	// the branch checked out there, read from its .git (kept 20 s: the lists repaint often)
	std::string branch;
	if (!where.empty()) {
		auto& cached = branches_[where];
		const int64_t now = now_seconds();
		if (cached.first == 0 || now - cached.first > 20) cached = { now, claude::head_branch(fs::path(where)) };
		branch = cached.second;
	}
	return claude::session_subtitle(project, branch, time);
}

void ClaudeSessions::rename_inline(const std::string& key, std::function<Rid()> label) {
	post_ui([this, key, label = std::move(label), alive = std::weak_ptr<bool>(alive_)] {
		const auto a = alive.lock();
		const SessionRecord* r = a && *a ? record(key) : nullptr;
		if (!r) return;
		const std::string shown = r->title;
		const bool named = !r->custom_title.empty();
		claude::InlineRename::shared().begin(label ? label() : R_INVALID_ID, shown, [this, key, shown, named](std::optional<std::string> text) {
			// unchanged: nothing pinned (an automatic title stays automatic)
			if (text && (named || claude::clean_title(*text) != shown)) rename_session(key, *text);
			else titles_changed(key); // the lists waited while the field was open
		});
	});
}

void ClaudeSessions::rename_focused() {
	if (claude::AgentView* v = focus_view(); v && v->valid()) {
		v->show();
		v->begin_rename();
		return;
	}
	const std::string key = selected_key_.empty() ? context_key_ : selected_key_;
	const SessionRecord* r = record(key);
	if (!r) return app_.status("No session to rename: open one first.");
	// no tab to edit it in: a small dialog
	if (const auto text = prompt_text(app_.window(), "Rename Session", "The session's name (empty: the automatic title)", r->title)) rename_session(key, *text);
}

void ClaudeSessions::session_menu(const std::string& key, float x, float y, std::function<void()> rename) {
	menu_key_ = key;
	menu_rename_ = std::move(rename);
	if (session_menu_ != R_INVALID_ID) Rwidget_destroy(session_menu_);
	session_menu_ = Rwidget_create(R_WIDGET_MENU);
	auto add = [this](const char* text, uintptr_t id) {
		const Rid item = Rmenu_add_item(session_menu_, text);
		Rmenu_item_set_clicked_callback(item, &ClaudeSessions::on_session_menu, this);
		Rwidget_set_user_handle(item, reinterpret_cast<void*>(id));
		return item;
	};
	add("Open", 1);
	Rmenu_add_separator(session_menu_);
	const Rid rename_item = add("Rename\xE2\x80\xA6", 2);
	Rmenu_item_set_shortcut(rename_item, R_KEY_F2, 0);
	add("Generate Title", 3);
	const SessionRecord* r = record(key);
	if (r && !r->custom_title.empty()) add("Use Automatic Title", 4);
	Rmenu_open(session_menu_, app_.window(), x, y);
}

void ClaudeSessions::on_session_menu(Rid item, void* user_data) {
	auto* self = static_cast<ClaudeSessions*>(user_data);
	const auto id = reinterpret_cast<uintptr_t>(Rwidget_get_user_handle(item));
	const std::string key = self->menu_key_;
	auto rename = self->menu_rename_;
	// after the menu closed (the field must get the keyboard)
	post_ui([self, id, key, rename] {
		switch (id) {
		case 1: self->open_session(key); break;
		case 2:
			if (rename) rename();
			else if (const SessionRecord* r = self->record(key)) {
				if (const auto text = prompt_text(self->app_.window(), "Rename Session", "The session's name (empty: the automatic title)", r->title))
					self->rename_session(key, *text);
			}
			break;
		case 3: self->regenerate_title(key); break;
		case 4: self->rename_session(key, {}); break;
		default: break;
		}
	});
}

bool ClaudeSessions::tab_menu(Rid page, float x, float y) {
	for (const auto& v : views_) {
		if (!v || !v->valid() || v->root() != page) continue;
		const std::string key = v->key();
		session_menu(key, x, y, [this, key] {
			if (claude::AgentView* w = view_of(key)) {
				w->show();
				w->begin_rename();
			}
		});
		return true;
	}
	return false;
}

void ClaudeSessions::titles_changed(const std::string& key) {
	if (claude::AgentView* v = view_of(key)) v->titles_changed();
	if (key == context_key_ && !key.empty()) {
		if (const SessionRecord* r = record(key)) app_.workspace().set_context_label("\xE2\x9C\xA6 " + claude::middle_ellipsis(claude::shown_title(*r), 48));
	}
	refresh_list();
	app_.explorer().refresh_session_rows();
	activity_changed(); // the inbox, the board
}

std::string ClaudeSessions::session_title(const std::string& key) const {
	for (const auto& r : records_) {
		if (r.key == key) return claude::shown_title(r);
	}
	return {};
}

fs::path ClaudeSessions::session_folder(const std::string& key) const {
	for (const auto& r : records_) {
		if (r.key == key) return fs::path(r.cwd.empty() ? r.repo : r.cwd);
	}
	return {};
}

bool ClaudeSessions::add_session_place(const std::string& key, const fs::path& dir, std::string& message) {
	const fs::path place = claude::place_of_dir(dir, files::home());
	if (place.empty()) {
		message = files::generic(dir) + " is not a place: a place is a folder with its own .git (a repository or worktree root), never the home folder";
		return false;
	}
	// the context's session: a folder of the workspace now; another session: saved with it
	if (key == context_key_ && !context_key_.empty()) {
		app_.workspace().add_folders({ place });
	} else {
		const fs::path file = claude::session_workspace_file(key);
		WorkspaceFile ws;
		if (const auto old = WorkspaceFile::load(file)) ws = *old;
		const bool known = std::any_of(ws.folders.begin(), ws.folders.end(), [&](const fs::path& f) { return files::same_path(f, place); });
		if (!known) {
			ws.folders.push_back(place);
			ws.names.resize(ws.folders.size());
			std::error_code error;
			fs::create_directories(file.parent_path(), error);
			ws.save(file);
		}
	}
	// it was removed by the user before: asked again explicitly, it comes back
	std::vector<fs::path> removed = claude::load_removed(key);
	if (std::erase_if(removed, [&](const fs::path& r) { return files::same_path(r, place); }) > 0) claude::save_removed(key, removed);
	message = "Added " + files::generic(place) + " to the session's places";
	return true;
}

void ClaudeSessions::set_session_status(const std::string& key, AgentStatus status) {
	status.time = now_seconds();
	if (claude::AgentView* v = view_of(key)) v->set_agent_status(status.text, status.state);
	const bool waiting = status.state == "waiting";
	statuses_[key] = std::move(status);
	if (waiting) attention(key);
	else activity_changed();
	app_.explorer().refresh_claude();
}

const ClaudeSessions::AgentStatus* ClaudeSessions::session_status(const std::string& key) const {
	const auto it = statuses_.find(key);
	return it == statuses_.end() ? nullptr : &it->second;
}

std::vector<ClaudeSessions::ReviewMark>& ClaudeSessions::reviews_of(const std::string& key) const {
	auto it = reviews_.find(key);
	if (it != reviews_.end()) return it->second;
	std::vector<ReviewMark> list;
	std::string text;
	if (files::read(review_file(key), text)) {
		if (const auto v = Json::parse(text); v && v->is_object()) {
			for (const Json& m : (*v)["files"].items()) {
				ReviewMark mark;
				mark.path = m["path"].as_string();
				mark.note = m["note"].as_string();
				mark.time = static_cast<int64_t>(m["time"].as_number());
				if (!mark.path.empty()) list.push_back(std::move(mark));
			}
		}
	}
	return reviews_.emplace(key, std::move(list)).first->second;
}

const std::vector<ClaudeSessions::ReviewMark>& ClaudeSessions::review_marks(const std::string& key) const { return reviews_of(key); }

void ClaudeSessions::mark_for_review(const std::string& key, std::vector<ReviewMark> marks, const std::string& summary) {
	std::vector<ReviewMark>& list = reviews_of(key);
	const int64_t now = now_seconds();
	for (ReviewMark& m : marks) {
		m.time = now;
		// asked again: the newest note, back on top
		std::erase_if(list, [&](const ReviewMark& old) { return files::same_path(old.path, m.path); });
		list.insert(list.begin(), std::move(m));
	}
	// a file asked again leaves the "reviewed" set of its session, so it shows as to review
	if (SessionRecord* r = record(key)) {
		for (const ReviewMark& m : list) {
			if (m.time != now) continue;
			for (auto it = r->reviewed.begin(); it != r->reviewed.end();) {
				const bool same = files::same_path(fs::path(*it), fs::path(m.path)) ||
					(m.path.size() > it->size() && m.path.compare(m.path.size() - it->size(), it->size(), *it) == 0 && m.path[m.path.size() - it->size() - 1] == '/');
				it = same ? r->reviewed.erase(it) : std::next(it);
			}
		}
		save();
	}
	Json files_json = Json::array();
	for (const ReviewMark& m : list) files_json.push(Json::object({ { "path", m.path }, { "note", m.note }, { "time", static_cast<double>(m.time) } }));
	const fs::path file = review_file(key);
	std::error_code error;
	fs::create_directories(file.parent_path(), error);
	files::write(file, Json::object({ { "summary", summary }, { "files", std::move(files_json) } }).dump());
	if (claude::AgentView* v = view_of(key)) {
		v->refresh_changes();
		v->update_ai(); // the flags on top of AI CHANGES
	}
	attention(key);
	app_.status("Claude asks you to review {} file{}{}", marks.size(), marks.size() == 1 ? "" : "s", summary.empty() ? std::string() : ": " + summary);
	working_.clear(); // the places' counts are rebuilt
	update_working();
}

void ClaudeSessions::review_done(const std::string& key, const std::string& path) {
	std::vector<ReviewMark>& list = reviews_of(key);
	const size_t before = list.size();
	std::erase_if(list, [&](const ReviewMark& m) { return files::same_path(fs::path(m.path), fs::path(path)); });
	if (list.size() == before) return;
	Json files_json = Json::array();
	for (const ReviewMark& m : list) files_json.push(Json::object({ { "path", m.path }, { "note", m.note }, { "time", static_cast<double>(m.time) } }));
	files::write(review_file(key), Json::object({ { "summary", std::string() }, { "files", std::move(files_json) } }).dump());
	if (claude::AgentView* v = view_of(key)) v->update_ai();
	activity_changed();
}

bool ClaudeSessions::show_session_diff(const std::string& key, const fs::path& file, const fs::path& place, std::string& message) {
	claude::AgentView* v = view_of(key);
	if (!v) {
		message = "the session has no tab open in the editor";
		return false;
	}
	v->show();
	const auto& groups = v->groups();
	if (!file.empty()) {
		for (size_t gi = 0; gi < groups.size(); ++gi) {
			const auto& g = groups[gi];
			for (const claude::ReviewFile& f : g.files) {
				const fs::path full = g.root.empty() ? fs::path(f.path) : g.root / fs::path(f.path);
				if (files::same_path(full, file)) {
					v->show_diff(gi, f.path);
					message = "Showing the diff of " + files::generic(full);
					return true;
				}
			}
		}
		message = files::generic(file) + " has no change the session knows of";
		return false;
	}
	if (!place.empty()) {
		for (size_t gi = 0; gi < groups.size(); ++gi) {
			if (!groups[gi].root.empty() && files::same_path(groups[gi].root, place)) {
				v->diff_group(gi);
				message = "Showing the diff of " + files::generic(place);
				return true;
			}
		}
		message = files::generic(place) + " is not one of the session's places";
		return false;
	}
	v->show_all_diffs();
	message = "Showing everything the session changed";
	return true;
}

void ClaudeSessions::open_touched(const WorkingProject& project, const std::string& path) {
	const fs::path full = project.root.empty() ? fs::path(path) : project.root / fs::path(path);
	const auto file = std::find_if(project.files.begin(), project.files.end(), [&](const WorkingProject::File& f) { return f.path == path; });
	claude::AgentView* v = view_of(project.session);
	if (v && !project.root.empty() && file != project.files.end() && file->status != ' ') {
		const auto& groups = v->groups();
		for (size_t gi = 0; gi < groups.size(); ++gi) {
			if (files::same_path(groups[gi].root, project.root)) {
				v->show_diff(gi, path);
				return;
			}
		}
	}
	app_.docs().open(full);
}

} // namespace ed

namespace ed {

claude::ClipList* ClaudeSessions::clips_of(const std::string& key) {
	if (key.empty()) return nullptr;
	auto& slot = clips_[key];
	if (!slot) {
		slot = std::make_unique<claude::ClipList>(claude::clips_file(key));
		slot->load();
	}
	return slot.get();
}

void ClaudeSessions::clips_changed(const std::string& key) {
	const claude::ClipList* list = clips_of(key);
	if (claude::AgentView* v = view_of(key)) v->set_clip_count(list ? list->items().size() : 0);
	if (clips_modal_) clips_modal_->refresh(key);
}

void ClaudeSessions::save_clip(const std::string& key, int block, const std::string& text, std::string source, std::string emoji) {
	claude::ClipList* list = clips_of(key);
	if (!list) return;
	claude::Clip c;
	c.text = text;
	c.block = block;
	claude::AgentView* v = view_of(key);
	// who said it: the teammate of that message (a report), else the session's main one
	if (source.empty() && v && block >= 0 && static_cast<size_t>(block) < v->session().conversation().size()) {
		const claude::Block& b = v->session().conversation().blocks()[static_cast<size_t>(block)];
		if (b.kind == claude::Block::Kind::User) source = "You";
		else {
			const team::Teammate& who = app_.team().who(b.agent.empty() ? v->session().agent() : b.agent);
			source = who.name;
			emoji = who.emoji;
		}
		c.block_start = v->block_text(block).substr(0, 64);
	}
	c.source = std::move(source);
	c.emoji = std::move(emoji);
	if (list->add(std::move(c)).empty()) return;
	list->save();
	clips_changed(key);
	app_.toast().show(Toast::Kind::Info, "\xF0\x9F\x93\x8C Saved to the session's clips", "Open", [this, key] { show_clips(key); }, 3.0);
}

void ClaudeSessions::save_selection_clip() {
	claude::AgentView* v = focus_view();
	const std::string key = v ? v->key() : context_key_;
	if (key.empty()) {
		app_.status("Session clips: open a Claude session first.");
		return;
	}
	// the chat's selection first, else the selection of the file in front
	if (v) {
		if (const std::string chat = v->chat_selection(); !chat.empty()) {
			save_clip(key, -1, chat);
			return;
		}
	}
	if (Document* doc = app_.docs().current()) {
		if (const std::string text = doc->selected_text(); !text.empty()) {
			save_clip(key, -1, text, "You", "");
			return;
		}
	}
	app_.status("Session clips: select some text first (in the chat or in a file).");
}

void ClaudeSessions::show_clips(const std::string& key) {
	if (!clips_modal_) {
		claude::ClipsModal::Host host;
		host.clips = [this](const std::string& k) { return clips_of(k); };
		host.changed = [this](const std::string& k) { clips_changed(k); };
		host.insert = [this](const std::string& k, const std::string& text) {
			if (claude::AgentView* view = view_of(k)) view->insert_into_composer(text);
		};
		host.jump = [this](const std::string& k, int block, const std::string& start) {
			claude::AgentView* view = view_of(k);
			return view && view->jump_to_block(block, start);
		};
		host.title = [this](const std::string& k) { return session_title(k); };
		clips_modal_ = std::make_unique<claude::ClipsModal>(app_, std::move(host));
	}
	clips_modal_->open(key);
}

} // namespace ed

namespace ed {

void ClaudeSessions::set_zen(bool on) {
	zen_ = on;
	for (const auto& v : views_) {
		if (v->valid()) v->set_zen(on);
	}
}

// ---------------------------------------------------------------------------
//  What waits for the user (the inbox) and background sessions (routines)
// ---------------------------------------------------------------------------

std::vector<ClaudeSessions::Waiting> ClaudeSessions::waiting_items() {
	std::vector<Waiting> out;
	for (auto& v : views_) {
		if (!v->valid()) continue;
		const SessionRecord* r = record(v->key());
		Waiting w;
		w.key = v->key();
		w.title = r && !r->title.empty() ? r->title : claude::derive_title(v->session().conversation().title());
		if (w.title.empty()) w.title = "New session";
		w.agent = v->session().agent();
		w.folder = files::generic(v->session().cwd());
		const auto& blocks = v->session().conversation().blocks();
		for (size_t i = 0; i < blocks.size(); ++i) {
			const claude::Block& b = blocks[i];
			if (b.kind != claude::Block::Kind::Approval || b.answer != claude::Block::Answer::Pending) continue;
			if (!b.forward_key.empty()) continue; // another session's prompt: listed as that session's
			Waiting::Prompt p;
			p.block = i;
			p.tool = b.tool_name;
			p.arg = b.tool_arg;
			p.why = b.text;
			p.agent = b.agent;
			p.elicitation = b.request_kind == "elicitation";
			p.question = b.tool_name == claude::kAskTool;
			p.when = b.when;
			w.prompts.push_back(std::move(p));
		}
		w.stall = v->stalled();
		if (v->paused()) {
			w.paused = v->paused_label();
			std::string quoted = "> " + v->resume_text();
			for (size_t at = quoted.find('\n'); at != std::string::npos; at = quoted.find('\n', at + 1)) quoted.insert(at + 1, "> ");
			w.paused_detail = v->resume_at() > 0
				? std::format("A usage limit stopped it. It resumes by itself at {} and is told:\n\n{}", claude::clock_label(v->resume_at(), now_seconds()), quoted)
				: std::string("A usage limit stopped it; it does not resume by itself. **Resume now** once the limit has reset.");
			w.paused_since = v->paused_since();
		}
		if (const AgentStatus* st = session_status(v->key()); st && st->state == "waiting") {
			w.status = st->text;
			w.status_time = st->time;
		}
		w.reviews = review_marks(v->key());
		for (const auto& g : v->groups()) {
			if (g.conflicts > 0) w.conflicts.emplace_back(files::generic(g.root), g.conflicts);
		}
		if (w.prompts.empty() && w.stall.empty() && w.paused.empty() && w.status.empty() && w.reviews.empty() && w.conflicts.empty()) continue;
		out.push_back(std::move(w));
	}
	return out;
}

void ClaudeSessions::answer_prompt(const std::string& key, size_t block, bool allow) {
	claude::AgentView* v = view_of(key);
	if (!v) return;
	const auto& blocks = v->session().conversation().blocks();
	if (block >= blocks.size() || blocks[block].kind != claude::Block::Kind::Approval) return;
	if (blocks[block].tool_name == claude::kAskTool && allow) {
		open_session(key); // a question: answered in its chat
		return;
	}
	v->session().answer(block, allow ? claude::Block::Answer::Allowed : claude::Block::Answer::Denied);
	activity_changed();
}

void ClaudeSessions::stalled_action(const std::string& key, bool stop) {
	if (claude::AgentView* v = view_of(key)) stop ? v->stop_stalled() : v->resume_stalled();
}

void ClaudeSessions::paused_action(const std::string& key, const std::string& action) {
	claude::AgentView* v = view_of(key);
	if (!v) return;
	if (action == "resume") v->resume_after_limit(false);
	else if (action == "cancel") v->cancel_auto_resume();
	else if (action == "edit") v->edit_resume_message();
	activity_changed();
}

void ClaudeSessions::notify_resumed(const std::string& key) {
	claude::AgentView* v = view_of(key);
	const SessionRecord* r = record(key);
	if (!v) return;
	const team::Teammate& who = app_.team().who(v->session().agent());
	const std::string name = r ? claude::shown_title(*r) : std::string();
	const std::string text = std::format("{} resumed after the usage limit", who.name);
	app_.toast().show_as(app_.team().texture(who.mascot, who.color), Toast::Kind::Info, name.empty() ? text : std::format("{} ({})", text, name), "Open",
		[this, key] { open_session(key); }, 10.0);
	app_.status("{}", text);
	if (!Rwindow_is_active(app_.window())) notify(std::format("{} {}{}", who.emoji, who.name, name.empty() ? "" : " \xC2\xB7 " + name), text, app_.team().mascot_png(who));
}

bool ClaudeSessions::session_busy(const std::string& key) {
	claude::AgentView* v = view_of(key);
	if (!v) return false;
	const auto st = v->session().state();
	return st == claude::AgentSession::State::Working || st == claude::AgentSession::State::Waiting || st == claude::AgentSession::State::Starting;
}

std::string ClaudeSessions::start_background(const fs::path& cwd, const std::string& prompt, const Background& how,
	std::function<void(const std::string&, const std::string&, bool)> done) {
	if (cwd.empty() || prompt.empty()) return {};
	const fs::path root = claude::find_repo_root(cwd);
	SessionRecord fresh;
	fresh.key = std::format("{}-{}", now_seconds(), ++counter_);
	fresh.repo = files::generic(root.empty() ? cwd : root);
	fresh.cwd = files::generic(cwd);
	fresh.started = fresh.updated = now_seconds();
	fresh.agent = how.agent;
	fresh.auto_title = how.title; // the routine's name for it (the user can rename it)
	fresh.prompt = prompt.substr(0, 2000);
	claude::refresh_title(fresh);
	fresh.mode = how.mode.empty() || how.mode == "bypassPermissions" ? std::string("default") : how.mode;
	if (const std::string& id = engine::Registry::get().engine(engine_for(how.agent, how.engine)).id(); id != "claude") fresh.engine = id;
	if (!how.model.empty()) fresh.model = how.model;
	else if (const engine::EngineProfile* p = engine::Registry::get().engine(fresh.engine.empty() ? std::string("claude") : fresh.engine).profile_of(); p && !p->model.empty())
		fresh.model = p->model;
	records_.insert(records_.begin(), std::move(fresh));
	const std::string key = records_.front().key;
	quiet_.insert(key);
	if (how.draft && approvals_) approvals_->set_draft(key, true);
	// its view, not shown: its tab opens from AI SESSIONS or the inbox
	{
		const std::string keep_selected = selected_key_;
		claude::AgentView* v = open_view(records_.front(), false, false);
		selected_key_ = keep_selected;
		if (!v) {
			quiet_.erase(key);
			return {};
		}
		v->set_background(true);
		std::weak_ptr<bool> alive = alive_;
		auto previous = v->session().on_turn_finished;
		v->session().on_turn_finished = [this, alive, key, previous, done]() {
			if (previous) previous();
			const auto a = alive.lock();
			if (!a || !*a) return;
			claude::AgentView* view = view_of(key);
			if (!view) return;
			const claude::Conversation& conv = view->session().conversation();
			std::string said;
			bool failed = conv.last_turn().error;
			for (size_t i = conv.size(); i-- > 0;) {
				const claude::Block& b = conv.blocks()[i];
				if (b.kind == claude::Block::Kind::User) break;
				if (b.kind == claude::Block::Kind::Text && b.agent.empty()) said = said.empty() ? b.text : b.text + "\n\n" + said;
				if (b.kind == claude::Block::Kind::Error) failed = true;
			}
			if (done) done(key, said, failed);
		};
		v->session().send(prompt);
	}
	save();
	refresh_list();
	app_.explorer().refresh_session_rows();
	return key;
}

// ---- the Agents Board ----

std::vector<claude::AgentView*> ClaudeSessions::open_views() {
	std::vector<claude::AgentView*> out;
	for (auto& v : views_) {
		if (v->valid()) out.push_back(v.get());
	}
	return out;
}

const SessionRecord* ClaudeSessions::find_record(const std::string& id) const {
	if (id.empty()) return nullptr;
	for (const auto& r : records_) {
		if (r.key == id) return &r;
	}
	for (const auto& r : records_) {
		if (r.claude_id == id) return &r;
	}
	return nullptr;
}

void ClaudeSessions::set_reviewed(const std::string& key, const std::string& path, bool reviewed) {
	SessionRecord* r = record(key);
	if (!r) return;
	// GIT CHANGES keys a file of the session's own repository by its path in it, any other by its absolute path
	const std::string absolute = files::generic(fs::path(path));
	std::string relative;
	if (!r->repo.empty()) {
		const std::string root = files::generic(fs::path(r->repo));
		if (absolute.size() > root.size() + 1 && absolute.starts_with(root) && absolute[root.size()] == '/') relative = absolute.substr(root.size() + 1);
	}
	if (reviewed) r->reviewed.insert(relative.empty() ? absolute : relative);
	else {
		r->reviewed.erase(absolute);
		if (!relative.empty()) r->reviewed.erase(relative);
	}
	save();
	if (reviewed) review_done(key, absolute);
	if (claude::AgentView* v = view_of(key)) v->refresh_changes();
	activity_changed();
}

} // namespace ed
