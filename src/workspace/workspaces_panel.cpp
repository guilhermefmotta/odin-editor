#include "workspace/workspaces_panel.hpp"
#include "activity/activity_hub.hpp"

#include "app/editor_app.hpp"
#include "app/session.hpp"
#include "core/file_lock.hpp"
#include "core/files.hpp"
#include "core/ipc.hpp"
#include "core/log.hpp"
#include "core/modal_panel.hpp"
#include "core/ui_kit.hpp"
#include "engine/engine.hpp"
#include "editor/document_manager.hpp"
#include "remote/host.hpp"
#include "remote/remote_ui.hpp"
#include "remote/target.hpp"
#include "session/inline_rename.hpp"
#include "session/session_model.hpp"
#include "session/session_workspace.hpp"
#include "session/sessions.hpp"
#include "team/team.hpp"
#include "workspace/explorer.hpp"
#include "workspace/search_scope.hpp"
#include "workspace/sidebar_layout.hpp"
#include "workspace/workspace.hpp"
#include "workspace/workspace_bots.hpp"
#include "workspace/workspace_changes.hpp"
#include "workspace/workspace_review.hpp"
#include "workspace/workspace_roots.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <format>
#include <optional>

namespace ed {

namespace {

int64_t now_ms() {
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

fs::path list_file() { return files::config_dir() / "workspaces.json"; }
fs::path lock_file() { return files::config_dir() / "workspaces.lock"; }
fs::path list_write_lock() { return files::config_dir() / "workspaces.json.lock"; }
// held by the window a workspace is open in, for as long as it is
fs::path workspace_lock(const std::string& id) { return files::config_dir() / "workspaces" / (id + ".lock"); }

std::optional<wslist::List> read_list() {
	std::string text;
	if (!files::read(list_file(), text)) return std::nullopt;
	return wslist::parse(text);
}

// workspaces.json there but not readable as a list (cut short, edited by hand): kept aside as
// workspaces.json.bad-<ms> before a new list replaces it (the user's workspaces may be recovered from it)
void back_up_unreadable() {
	std::error_code error;
	if (!fs::exists(list_file(), error)) return;
	std::string text;
	if (files::read(list_file(), text) && wslist::parse(text)) return; // readable after all
	static std::string kept; // the text kept aside already (load, then the first save: once)
	if (text == kept) return;
	kept = text;
	const fs::path bad = list_file().string() + std::format(".bad-{}", static_cast<long long>(now_ms()));
	fs::copy_file(list_file(), bad, fs::copy_options::skip_existing, error);
	if (error) log::warn(std::format("workspaces: workspaces.json unreadable, and it could not be kept aside ({})", error.message()));
	else log::warn(std::format("workspaces: workspaces.json unreadable: kept as {}, starting a new list", files::generic(bad)));
	std::fprintf(stderr, "[test] workspaces: unreadable list kept as %s\n", files::generic(bad).c_str());
}

std::string escape_xml(std::string_view text) {
	std::string out;
	for (char c : text) {
		if (c == '&') out += "&amp;";
		else if (c == '<') out += "&lt;";
		else if (c == '>') out += "&gt;";
		else if (c == '"') out += "&quot;";
		else out += c;
	}
	return out;
}

// a folder as the workspace's roots have it (a local one canonical: /tmp is /private/tmp on macOS)
std::string root_form(const fs::path& folder) {
	if (remote::is_remote_path(folder)) return wslist::normal(remote::canonical(files::generic(folder)));
	std::error_code error;
	const fs::path c = fs::weakly_canonical(folder, error);
	return wslist::normal(files::generic(error ? folder : c));
}

// a stored folder is there (a remote one is taken as there: its host says when it is reached)
bool root_exists(const std::string& root) {
	if (root.empty()) return false;
	if (remote::is_remote_path(fs::path(root))) return true;
	std::error_code error;
	return fs::is_directory(fs::path(root), error);
}

// the stored folders that are on disk now, in their order
std::vector<std::string> present_roots(const std::vector<std::string>& roots) {
	std::vector<std::string> out;
	for (const std::string& r : roots)
		if (root_exists(r)) out.push_back(r);
	return out;
}

std::vector<std::string> generic_roots(const WorkspaceRoots& roots) {
	std::vector<std::string> out;
	for (const WorkspaceRoot& r : roots.list()) out.push_back(wslist::normal(files::generic(r.path)));
	return out;
}

} // namespace

WorkspacesPanel::WorkspacesPanel(EditorApp& app) : Module(app), lock_(std::make_unique<FileLock>()), bots_(std::make_unique<WorkspaceBots>(app, *this)) {}
WorkspacesPanel::~WorkspacesPanel() = default;

void WorkspacesPanel::init() {
	load();

	auto& c = app_.commands();
	c.add("explorer.section.workspaces", "Explorer: Toggle Workspaces Section", "", [this] {
		app_.explorer().set_section_collapsed(sidebar::kWorkspaces, !app_.explorer().section_collapsed(sidebar::kWorkspaces));
	});
	c.add("workspace.rename", "Workspace: Rename\xE2\x80\xA6", "", [this] {
		const wslist::Entry* a = list_.active_entry();
		if (!a) return app_.status("No workspace yet: New Workspace\xE2\x80\xA6 makes one.");
		const std::string id = a->id;
		if (const auto text = prompt_text(app_.window(), "Rename Workspace", "The workspace's name (empty: Workspace N)", a->name)) rename(id, *text);
	});
	c.add("workspace.close", "Workspace: Close Workspace (its AI sessions stop)", "", [this] {
		if (!list_.active.empty()) close(list_.active);
	});
	c.add("workspace.stop", "Workspace: Stop Workspace (every bot at work in it)", "", [this] {
		if (!list_.active.empty()) stop(list_.active);
	});
	auto step = [this](int delta) {
		if (list_.items.size() < 2) return;
		const int at = std::max(0, list_.index_of(list_.active));
		const int n = static_cast<int>(list_.items.size());
		activate(list_.items[static_cast<size_t>(((at + delta) % n + n) % n)].id);
	};
	c.add("workspace.next", "Workspace: Next Workspace", "", [step] { step(1); });
	c.add("workspace.previous", "Workspace: Previous Workspace", "", [step] { step(-1); });

	const std::string content_xml = R"(<ScrollBox><VBox Name="workspaces.list" Spacing="1" Slot.Padding="4,0,4,4"/></ScrollBox>)";
	const Rid content = Rwidget_create_from_xml(content_xml.c_str(), content_xml.size());
	const std::string plus_xml =
		R"(<Button Name="workspaces.plus" AccessibleName="New workspace, session or bot" Style="Flat" OnClicked="workspaces.plus_menu" Tooltip="New Workspace, New Session, New Bot…">+</Button>)";
	const Rid plus = Rwidget_create_from_xml(plus_xml.c_str(), plus_xml.size());
	if (content != R_INVALID_ID) {
		list_box_ = Rwidget_find(content, "workspaces.list");
		app_.explorer().add_section(sidebar::kWorkspaces, "Workspaces", content, "explorer.section.workspaces", plus);
	}

	app_.workspace().on_changed([this](bool switched) { workspace_changed(switched); });
	app_.sessions().on_activity([this] {
		activity_timer_.start(0.25, false, [this] { update_activity(); });
	});
	// the rows' counts are the activity model's (src/activity): again when it changed
	app_.activity().model().subscribe([this] {
		if (!activity_timer_.active()) activity_timer_.start(0.05, false, [this] { update_activity(); });
	});
	bots_->init(); // the bots under each row (B5)
	started_ = true;
	refresh_repos();
	rebuild_rows();
}

void WorkspacesPanel::shutdown() {
	*alive_ = false;
	save_timer_.cancel();
	activity_timer_.cancel();
	bots_->shutdown();
	if (started_) {
		capture();
		save();
	}
	lock_->release(); // the next window keeps the list (the OS lets it go too when this one dies)
	owner_ = false;
	// its workspaces may open in another window now
	for (auto& [id, lock] : held_) lock->release();
	held_.clear();
	started_ = false;
}

// ---- the list, kept ----

void WorkspacesPanel::load() {
	// the first window holds workspaces.lock for its life (an OS lock: a crash lets it go); every
	// window writes the list through a merge (save), so this only tells which one came first
	owner_ = lock_->acquire(lock_file());
	if (!owner_) log::info(std::format("workspaces: another window ({}) runs too; the list is merged on each write", FileLock::holder_pid(lock_file())));
	std::string text;
	if (files::read(list_file(), text)) {
		if (auto read = wslist::parse(text)) list_ = std::move(*read);
		else back_up_unreadable();
	}
	base_ = list_;
	// the workspace last shown is open in another window (this one started beside it): not this one's
	if (!list_.active.empty() && !hold(list_.active)) {
		log::info(std::format("workspaces: {} is open in another window", list_.active));
		list_.active.clear();
	}
}

void WorkspacesPanel::save() {
	// read again and merged under the list's lock: what another window made, changed or closed
	// since this one read it stays (it writes its own workspaces only)
	FileLock lock;
	const bool locked = lock.acquire_wait(list_write_lock(), 500);
	const std::optional<wslist::List> read = read_list();
	if (!read) back_up_unreadable(); // (a missing file: nothing to keep)
	const wslist::List disk = read.value_or(base_);
	const wslist::List merged = wslist::merge(base_, list_, disk);
	std::error_code error;
	fs::create_directories(list_file().parent_path(), error);
	files::write(list_file(), wslist::to_json(merged).dump() + "\n");
	if (locked) lock.release();
	base_ = merged;
	const std::string active = list_.active; // the one this window shows (each window its own)
	const bool others = !(merged.items == list_.items);
	list_ = merged;
	list_.active = active;
	if (others && started_) {
		refresh_repos();
		post_ui([this, alive = std::weak_ptr<bool>(alive_)] {
			if (const auto a = alive.lock(); a && *a) rebuild_rows();
		});
	}
}

std::vector<std::string> WorkspacesPanel::missing_roots() const {
	const wslist::Entry* a = list_.active_entry();
	return a ? wslist::missing_roots(*a, [this](const std::string& r) { return cached_exists(r); }) : std::vector<std::string>();
}

bool WorkspacesPanel::reopen_missing() {
	if (!started_ || !applied_) return false;
	const wslist::Entry* a = list_.active_entry();
	if (!a) return false;
	const std::vector<std::string> present = present_roots(a->roots);
	if (present.empty() || wslist::same_roots(generic_roots(app_.workspace().roots()), present)) return false;
	// a folder of the workspace is there again (a drive mounted, a folder moved back)
	bool back = false;
	for (const std::string& r : present)
		if (app_.workspace().roots().root_of(fs::path(r)) < 0) back = true;
	if (!back) return false;
	log::info(std::format("workspaces: a missing folder of {} is back", a->name));
	std::fprintf(stderr, "[test] workspaces: missing folder back in %s\n", a->id.c_str());
	if (!app_.workspace().has_folder()) {
		applied_ = false; // none of its folders was open: opened as a switch does
		return activate(a->id);
	}
	std::vector<fs::path> folders;
	for (const std::string& r : present) folders.emplace_back(r);
	app_.workspace().restore_folders(folders);
	return true;
}

void WorkspacesPanel::sync() {
	if (!started_) return;
	reopen_missing();
	const std::optional<wslist::List> disk = read_list();
	if (!disk) return;
	wslist::List merged = wslist::merge(base_, list_, *disk);
	base_ = *disk;
	merged.active = list_.active;
	if (merged == list_) return;
	list_ = std::move(merged);
	refresh_repos();
	rebuild_rows();
}

bool WorkspacesPanel::hold(const std::string& id) {
	if (id.empty()) return false;
	if (held_.count(id)) return true;
	auto lock = std::make_unique<FileLock>();
	if (!lock->acquire(workspace_lock(id))) return false;
	held_[id] = std::move(lock);
	return true;
}

void WorkspacesPanel::let_go(const std::string& id) {
	const auto it = held_.find(id);
	if (it == held_.end()) return;
	it->second->release();
	held_.erase(it);
	log::info(std::format("workspaces: {} may open in another window now", id));
}

bool WorkspacesPanel::held_elsewhere(const std::string& id) {
	if (id.empty() || held_.count(id)) return false;
	FileLock probe;
	if (!probe.acquire(workspace_lock(id))) return true;
	probe.release(false);
	return false;
}

void WorkspacesPanel::ask_owner_to_focus(const std::string& id, const std::string& session) {
	const long long pid = FileLock::holder_pid(workspace_lock(id));
	if (pid <= 0) return;
	const std::string endpoint = ipc::endpoint_for_pid(pid);
	std::fprintf(stderr, "[test] workspaces: %s is open in window %lld: asked it to show it%s%s\n", id.c_str(), pid, session.empty() ? "" : " with session ",
		session.c_str());
	std::weak_ptr<bool> alive = alive_;
	run_async([alive, id, session, endpoint] {
		ipc::Client client(endpoint);
		std::string error;
		Json params = Json::object({ { "id", id } });
		if (!session.empty()) params.set("session", Json(session));
		const std::optional<Json> r = client.call("focus_workspace", params, error);
		if (r) return;
		post_ui([alive, error] {
			if (const auto a = alive.lock(); a && *a) log::warn("workspaces: the window that has it did not answer (" + error + ")");
		});
	});
}

bool WorkspacesPanel::focus_from_other_window(const std::string& id, const std::string& session) {
	std::fprintf(stderr, "[test] workspaces: another window asks to show %s%s%s\n", id.c_str(), session.empty() ? "" : " with session ", session.c_str());
	if (!started_ || !list_.find(id) || !held_.count(id)) return false;
	const bool ok = id == list_.active || activate(id);
	// the session it asked for in front (its tab here: shown, not opened a second time elsewhere)
	if (ok && !session.empty() && app_.sessions().find_record(session)) app_.sessions().open_session(session);
	Rwindow_focus(app_.window());
	return ok;
}

void WorkspacesPanel::save_soon() {
	if (started_) save_timer_.start(0.5, false, [this] {
		capture();
		save();
	});
}

void WorkspacesPanel::capture() {
	wslist::Entry* a = list_.active_entry();
	if (!a || !applied_ || capture_frozen_) return;
	std::string front;
	a->sessions = app_.sessions().shown_sessions(front);
	a->front = front;
}

void WorkspacesPanel::capture_for_quit(bool frozen) {
	if (frozen) {
		capture_frozen_ = false;
		capture();
		save(); // as they are now: what closing the editor tabs does next is not the user's layout
	}
	capture_frozen_ = frozen;
}

void WorkspacesPanel::roots_left(const std::string& id, const std::vector<std::string>& before, const std::vector<std::string>& after) {
	for (const std::string& r : before)
		if (std::none_of(after.begin(), after.end(), [&](const std::string& x) { return wslist::same_path(x, r); }))
			app_.workspace_changes().folder_left(id, r, after);
}

void WorkspacesPanel::switch_committed(const std::string& id) {
	if (!started_ || id.empty() || !list_.find(id)) return;
	list_.active = id;
}

bool WorkspacesPanel::cached_exists(const std::string& root) const {
	const auto it = root_on_disk_.find(root);
	return it == root_on_disk_.end() || it->second;
}

void WorkspacesPanel::check_roots() {
	if (roots_checking_) {
		roots_again_ = true;
		return;
	}
	std::vector<std::string> roots;
	for (const wslist::Entry& e : list_.items) roots.insert(roots.end(), e.roots.begin(), e.roots.end());
	if (roots.empty()) return;
	roots_checking_ = true;
	std::weak_ptr<bool> alive = alive_;
	run_async([this, alive, roots = std::move(roots)] {
		auto found = std::make_shared<std::map<std::string, bool>>();
		for (const std::string& r : roots) (*found)[r] = root_exists(r);
		post_ui([this, alive, found] {
			if (const auto a = alive.lock(); !a || !*a) return;
			roots_checking_ = false;
			const bool changed = std::any_of(found->begin(), found->end(), [&](const auto& kv) { return cached_exists(kv.first) != kv.second; });
			root_on_disk_ = std::move(*found);
			const bool again = std::exchange(roots_again_, false);
			if (changed) {
				rows_from_check_ = !again;
				rebuild_rows();
				rows_from_check_ = false;
			} else if (again) {
				check_roots();
			}
		});
	});
}

void WorkspacesPanel::refresh_repos() {
	repos_.clear();
	for (const wslist::Entry& e : list_.items) {
		std::vector<std::string>& out = repos_[e.id];
		for (const std::string& r : e.roots) {
			if (files::is_remote(fs::path(r))) continue;
			const fs::path repo = session::find_repo_root(fs::path(r));
			if (!repo.empty()) out.push_back(wslist::normal(files::generic(repo)));
		}
	}
}

std::string WorkspacesPanel::name() const {
	const wslist::Entry* a = list_.active_entry();
	return a ? a->name : std::string();
}

bool WorkspacesPanel::custom_name() const {
	const wslist::Entry* a = list_.active_entry();
	return a && a->custom;
}

// ---- which workspace ----

std::string WorkspacesPanel::workspace_of(const session::SessionRecord& r, bool* by_active) const {
	const wslist::Assignment a = wslist::assign(list_, r.workspace, r.cwd.empty() ? r.repo : r.cwd, r.repo,
		[this](const wslist::Entry& e) {
			const auto it = repos_.find(e.id);
			return it == repos_.end() ? std::vector<std::string>() : it->second;
		});
	if (by_active) *by_active = a.why == wslist::Why::Active;
	return a.id;
}

wslist::Listing WorkspacesPanel::listing_of(const session::SessionRecord& r) const {
	return wslist::listing(list_, r.workspace, r.cwd.empty() ? r.repo : r.cwd, r.repo, [this](const wslist::Entry& e) {
		const auto it = repos_.find(e.id);
		return it == repos_.end() ? std::vector<std::string>() : it->second;
	});
}

bool WorkspacesPanel::pinned(const session::SessionRecord& r) const { return wslist::pinned(list_, r.workspace); }

std::string WorkspacesPanel::workspace_for_folder(const fs::path& folder, bool create) {
	const std::string where = root_form(folder);
	const std::string repo = files::is_remote(folder) ? std::string() : wslist::normal(files::generic(session::find_repo_root(folder)));
	const wslist::ReposOf repos_of = [this](const wslist::Entry& e) {
		const auto it = repos_.find(e.id);
		return it == repos_.end() ? std::vector<std::string>() : it->second;
	};
	// the workspace shown holds it: there (another workspace on the same folder has its own sessions)
	if (const wslist::Entry* a = list_.active_entry(); a && wslist::holds(*a, where, repo, repos_of)) return a->id;
	const std::string owner = wslist::owner_of(list_, where, repo, repos_of);
	if (!owner.empty()) return owner;
	if (wslist::Entry* a = list_.active_entry(); a && a->roots.empty()) {
		a->roots = { where };
		refresh_repos();
		return a->id;
	}
	if (!create && !list_.active.empty()) return list_.active;
	const std::string id = wslist::add(list_, { where }, now_ms());
	if (list_.active.empty()) list_.active = id;
	refresh_repos();
	save_soon();
	rebuild_rows();
	return id;
}

// ---- switching ----

bool WorkspacesPanel::route_open(const WorkspaceRoots& roots, const fs::path& file) {
	if (!started_) return false;
	const std::vector<std::string> wanted = generic_roots(roots);
	const std::string ws_file = file.empty() || session::is_session_workspace(file) ? std::string() : files::generic(file);
	std::string id = wslist::with_roots(list_, wanted);
	bool made = false;
	if (id.empty()) {
		if (wslist::Entry* a = list_.active_entry(); a && a->roots.empty()) {
			// a workspace without a folder yet (a new window's): it takes them
			a->roots = wanted;
			a->file = ws_file;
			id = a->id;
		} else {
			id = wslist::add(list_, wanted, now_ms());
			made = true;
			list_.find(id)->file = ws_file;
			// a .ced-workspace file's own name comes with it
			if (!ws_file.empty()) {
				if (const auto wf = WorkspaceFile::load(file); wf && !wf->name.empty()) wslist::rename(list_, id, wf->name);
			}
			log::info(std::format("workspaces: {} for {}", list_.find(id)->name, wanted.front()));
		}
		refresh_repos();
	} else if (id == list_.active && applied_ && wslist::same_roots(generic_roots(app_.workspace().roots()), wanted)) {
		return true; // already shown
	}
	// the switch cancelled: the workspace made for it goes
	if (!activate(id) && made) wslist::remove(list_, id);
	rebuild_rows();
	return true;
}

bool WorkspacesPanel::activate(const std::string& id) {
	if (!started_) return false;
	const wslist::Entry* target = list_.find(id);
	if (!target) return false;
	// (a folder missing on disk is kept in the entry, not opened: the ones there are compared)
	if (applied_ && id == list_.active && wslist::same_roots(generic_roots(app_.workspace().roots()), present_roots(target->roots))) {
		rebuild_rows();
		return true;
	}
	// one workspace opens in one window: another window has it, so that one is asked to show it
	if (!hold(id)) {
		app_.status("{} is open in another Odin window: that window was asked to show it.", target->name);
		ask_owner_to_focus(id);
		rebuild_rows();
		return false;
	}
	// the workspace left: its session tabs as they are
	const auto switch_started = std::chrono::steady_clock::now();
	capture();
	const std::string previous = list_.active;
	const bool was_applied = applied_;
	std::vector<fs::path> folders;
	for (const std::string& r : target->roots) folders.emplace_back(r);
	const fs::path file = target->file.empty() ? fs::path() : fs::path(target->file);
	log::info(std::format("workspaces: switch to {} ({})", target->name, wslist::folders_line(*target)));
	// a remote folder not connected yet: connected, then opened (it comes back here through route_open)
	if (!folders.empty() && remote::is_remote_path(folders.front())) {
		const auto at = remote::split_path(folders.front());
		const auto host = at ? remote::host_by_key(at->target.key()) : nullptr;
		if (at && (!host || !host->connected())) {
			list_.active = id;
			app_.remote().open_folder(folders.front());
			rebuild_rows();
			return true;
		}
	}
	// (it becomes the active one once the user did not cancel: switch_committed)
	if (!app_.workspace().switch_to(folders, file, id, !was_applied)) {
		list_.active = previous;
		if (id != previous) let_go(id);
		app_.status("Stayed in {}: the switch was cancelled.", name());
		rebuild_rows();
		return false;
	}
	list_.active = id; // (switch_committed did; the same folders and tabs key: no set_roots, no commit)
	applied_ = true;
	if (wslist::Entry* e = list_.find(id)) e->used = now_ms(); // `odin <its folder>` prefers it among same-folder workspaces
	// its folders as the window has them now (canonical); one missing on disk stays in the entry (shown
	// "missing"), opened again when it is back
	if (wslist::Entry* e = list_.find(id); e && app_.workspace().has_folder())
		e->roots = wslist::keep_missing(e->roots, generic_roots(app_.workspace().roots()), root_exists);
	refresh_repos();
	// its AI session tabs (the running ones shown again, the others reopened from their transcripts),
	// and what was in front
	wslist::Entry* e = list_.find(id);
	if (e) {
		const Document* doc = app_.docs().current();
		const fs::path doc_path = doc && !doc->untitled() ? doc->path() : fs::path();
		app_.sessions().show_sessions(e->sessions, e->front);
		if (e->front.empty() && !doc_path.empty()) app_.docs().open(doc_path);
	}
	save_soon();
	update_activity();
	rebuild_rows();
	app_.refresh_chrome();
	app_.status("Workspace: {}", name());
	std::fprintf(stderr, "[test] workspaces: switch to %s took %.1f ms\n", id.c_str(),
		std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - switch_started).count());
	// what its sessions asked to show while it was in the background (a file, a diff, a question)
	app_.workspace_changes().run_waiting(id);
	// the one left: nothing of it runs here any more (no session, nothing waiting): another window may open it
	if (!previous.empty() && previous != id && app_.sessions().activity_of(previous).sessions == 0 &&
		app_.workspace_changes().waiting(previous) == 0) {
		save(); // its tabs as they are, before another window may take it
		let_go(previous);
	}
	return true;
}

bool WorkspacesPanel::restore() {
	if (!started_) return false;
	const wslist::Entry* a = list_.active_entry();
	if (!a || a->roots.empty()) return false;
	// open in another window already (this one was started beside it): the start sheet instead
	if (!hold(a->id)) {
		log::info(std::format("workspaces: {} is open in another window; not restored here", a->name));
		list_.active.clear();
		return false;
	}
	return activate(a->id);
}

void WorkspacesPanel::new_workspace(const fs::path& folder, const std::string& engine, bool with_session) {
	if (folder.empty()) return;
	sync(); // what another window made (its names: the new one's default name is free)
	const std::string where = root_form(folder);
	std::string id;
	bool made = false;
	if (wslist::Entry* a = list_.active_entry(); a && a->roots.empty()) {
		a->roots = { where };
		id = a->id;
	} else {
		id = wslist::add(list_, { where }, now_ms());
		made = true;
	}
	refresh_repos();
	if (!activate(id)) {
		if (made) wslist::remove(list_, id);
		rebuild_rows();
		return;
	}
	set_engine_here(engine);
	if (with_session) app_.sessions().new_session(folder, "maestro", engine);
	save_soon();
}

std::string WorkspacesPanel::engine_here() const {
	const wslist::Entry* a = list_.active_entry();
	// an engine taken out of the settings since: the default one
	if (!a || a->engine.empty()) return {};
	const auto& all = engine::Registry::get().all();
	return std::any_of(all.begin(), all.end(), [&](const auto& e) { return e->id() == a->engine; }) ? a->engine : std::string();
}

void WorkspacesPanel::set_engine_here(const std::string& engine) {
	wslist::Entry* a = list_.active_entry();
	// the default engine is not written down: the workspace follows it when it changes
	const std::string kept = engine == engine::Registry::get().default_id() ? std::string() : engine;
	if (!a || a->engine == kept) return;
	a->engine = kept;
	save_soon();
}

void WorkspacesPanel::workspace_changed(bool) {
	if (!started_) return;
	// a folder added or removed (or the folders a switch opened): the active workspace's own
	wslist::Entry* a = list_.active_entry();
	const Workspace& ws = app_.workspace();
	if (!a && ws.has_folder()) {
		// none yet (the list was empty): this one is the first
		list_.active = wslist::add(list_, generic_roots(ws.roots()), now_ms());
		hold(list_.active);
		a = list_.active_entry();
		applied_ = true;
	}
	if (a && applied_ && ws.has_folder()) {
		const std::vector<std::string> before = a->roots;
		a->roots = wslist::keep_missing(a->roots, generic_roots(ws.roots()), root_exists);
		roots_left(a->id, before, a->roots);
		a->file = ws.file().empty() || session::is_session_workspace(ws.file()) ? std::string() : files::generic(ws.file());
	}
	refresh_repos();
	save_soon();
	rebuild_rows();
	app_.refresh_chrome();
}

void WorkspacesPanel::sessions_changed() {
	save_soon();
	update_activity();
}

void WorkspacesPanel::update_activity() {
	if (!started_) return;
	std::map<std::string, wslist::Activity> now = app_.sessions().activities(); // one pass for every row
	std::erase_if(now, [this](const auto& kv) { return !list_.find(kv.first); });
	for (const wslist::Entry& e : list_.items) now.try_emplace(e.id);
	if (now == activity_) return;
	activity_ = std::move(now);
	rebuild_rows();
}

// ---- the rows ----

void WorkspacesPanel::rebuild_rows() {
	if (!started_) return;
	if (!rows_from_check_) check_roots(); // which folders are missing: found on a worker, the rows again when it changed
	app_.workspace_changes().workspaces_changed(); // which workspaces share folders now
	app_.explorer().set_section_count(sidebar::kWorkspaces, std::to_string(list_.items.size()));
	if (list_box_ == R_INVALID_ID || !app_.explorer().panel_shown(sidebar::kWorkspaces)) return;
	if (session::InlineRename::shared().active()) return; // a name being edited in a row: after it
	Rwidget_clear_children(list_box_);
	bindings_.clear();
	rows_.clear();
	bots_->begin();
	if (list_.items.empty()) {
		const std::string xml = R"(<Label Class="dim" FontSize="11" Wrap="true" Slot.Padding="6,4">No workspace yet: + starts one (its folder).</Label>)";
		if (const Rid hint = Rwidget_create_from_xml(xml.c_str(), xml.size()); hint != R_INVALID_ID) Rwidget_add_child(list_box_, hint);
		return;
	}
	for (size_t i = 0; i < list_.items.size(); ++i) {
		const wslist::Entry& w = list_.items[i];
		const bool current = w.id == list_.active;
		const auto it = activity_.find(w.id);
		const wslist::Activity act = it == activity_.end() ? wslist::Activity{} : it->second;
		// what its sessions asked to show while it was not shown waits for it: "needs you"
		const size_t asks = app_.workspace_changes().waiting(w.id);
		const char* dot_class = act.stuck > 0 || act.waiting > 0 || asks > 0 ? "t-amber" : act.working > 0 ? "t-emerald" : current ? "t-cyan" : "dim";
		std::string line = wslist::folders_line(w);
		if (const std::string s = wslist::sessions_line(act); !s.empty()) line += " \xC2\xB7 " + s;
		if (asks > 0 && act.waiting == 0) line += " \xC2\xB7 needs you";
		if (const std::string c = wsledger::changes_line(app_.workspace_changes().ledger(w.id).files.size()); !c.empty()) line += " \xC2\xB7 " + c;
		const std::vector<std::string> missing = wslist::missing_roots(w, [this](const std::string& r) { return cached_exists(r); });
		if (!missing.empty())
			line += missing.size() == w.roots.size() ? std::string(" \xC2\xB7 missing") : std::format(" \xC2\xB7 {} missing", missing.size());
		std::string tip;
		for (const std::string& r : w.roots)
			tip += r + (std::find(missing.begin(), missing.end(), r) != missing.end() ? "  (missing: not on disk now; back when it is)\n" : "\n");
		if (w.roots.empty()) tip += "No folder yet\n";
		if (asks > 0) tip += std::format("{} request{} of its sessions wait{} for it\n", asks, asks == 1 ? "" : "s", asks == 1 ? "s" : "");
		tip += current ? "Shown now \xC2\xB7 double-click: all its sessions \xC2\xB7 F2: rename \xC2\xB7 right click: more"
					   : "click: switch to it \xC2\xB7 double-click: all its sessions \xC2\xB7 F2: rename \xC2\xB7 right click: more";
		const std::string xml = std::format(
			R"(<Button Style="Flat" Class="{}" Tooltip="{}"><HBox Spacing="6" Slot.Padding="2,2">
				<Button Name="ws.fold" AccessibleName="Show or hide its bots" Style="Flat" Slot.VAlign="Center" Tooltip="Show / hide its bots"><Label Class="muted" FontSize="14" MinWidth="12">{}</Label></Button>
				<Label Class="{}" FontSize="12" Slot.VAlign="Center">{}</Label>
				<VBox Slot.Fill="1" Spacing="0">
					<Label Name="workspace.title" FontSize="13" Wrap="false">{}</Label>
					<Label Class="muted" FontSize="11" Wrap="false">{}</Label>
				</VBox>
			</HBox></Button>)",
			current ? "navrow-active" : "navrow", escape_xml(tip), bots_->disclosure(w, current), dot_class, "\xE2\x97\x8F", escape_xml(w.name), escape_xml(line));
		const Rid row = Rwidget_create_from_xml(xml.c_str(), xml.size());
		if (row == R_INVALID_ID) continue;
		Rwidget_add_child(list_box_, row);
		bindings_.push_back({ this, i });
		Rbutton_set_clicked_callback(row, &WorkspacesPanel::on_row_clicked, &bindings_.back());
		Rwidget_set_event_callback(row, &WorkspacesPanel::on_row_event, &bindings_.back());
		rows_.push_back(row);
		bots_->add(list_box_, row, w, current); // its bots below it
	}
}

void WorkspacesPanel::on_row_clicked(Rid, void* user_data) {
	const auto* b = static_cast<const RowBinding*>(user_data);
	WorkspacesPanel* self = b->self;
	const size_t index = b->index;
	post_ui([self, index] {
		if (index >= self->list_.items.size()) return;
		// a row that needs the user fronts what waits there (B2e), else it switches as usual
		const std::string id = self->list_.items[index].id;
		if (!self->bots_->front_waiting(id)) self->activate(id);
	});
}

int WorkspacesPanel::on_row_event(Rid, const REvent* event, void* user_data) {
	const auto* b = static_cast<const RowBinding*>(user_data);
	WorkspacesPanel* self = b->self;
	const size_t index = b->index;
	if (event->type == R_EVENT_MOUSE_DOWN && event->button == R_MOUSE_LEFT && event->clicks == 2) {
		post_ui([self, index] { self->show_all_sessions(index); });
		return R_TRUE;
	}
	if (event->type == R_EVENT_KEY_DOWN && event->key == R_KEY_F2 && event->modifiers == 0) {
		post_ui([self, index] { self->rename_row(index, true); });
		return R_TRUE;
	}
	if (event->type == R_EVENT_MOUSE_DOWN && event->button == R_MOUSE_RIGHT) {
		const float x = event->x, y = event->y;
		post_ui([self, index, x, y] { self->open_menu(index, x, y); });
		return R_TRUE;
	}
	return R_FALSE;
}

void WorkspacesPanel::open_menu(size_t index, float x, float y) {
	if (index >= list_.items.size()) return;
	menu_index_ = index;
	const wslist::Entry& w = list_.items[index];
	if (menu_ != R_INVALID_ID) Rwidget_destroy(menu_);
	menu_ = Rwidget_create(R_WIDGET_MENU);
	auto add = [this, x, y](const char* text, uintptr_t id) {
		const Rid item = Rmenu_add_item(menu_, text);
		Rwidget_set_user_handle(item, reinterpret_cast<void*>(id));
		struct Where {
			WorkspacesPanel* self;
			float x, y;
		};
		static Where where;
		where = { this, x, y };
		Rmenu_item_set_clicked_callback(item, [](Rid item, void* user_data) {
			const Where at = *static_cast<Where*>(user_data);
			WorkspacesPanel* self = at.self;
			const auto id = reinterpret_cast<uintptr_t>(Rwidget_get_user_handle(item));
			const size_t index = self->menu_index_;
			// after the menu closed (a field or a dialog takes the keyboard)
			post_ui([self, id, index, at] {
				if (index >= self->list_.items.size()) return;
				const std::string ws = self->list_.items[index].id;
				switch (id) {
				case 1: self->activate(ws); break;
				case 2: self->rename_row(index, false); break;
				case 3: self->add_folder(ws); break;
				case 4: self->remove_folder(ws, at.x, at.y); break;
				case 5: self->close(ws); break;
				case 8: self->stop(ws); break;
				case 9: self->show_all_sessions(index); break;
				case 6:
					if (ws != self->list_.active && !self->activate(ws)) break;
					self->app_.workspace_changes().show();
					break;
				case 7:
					if (ws != self->list_.active && !self->activate(ws)) break;
					self->app_.workspace_changes().review().open();
					break;
				default: break;
				}
			});
		}, &where);
		return item;
	};
	if (w.id != list_.active) add("Switch to Workspace", 1);
	add("All Sessions\xE2\x80\xA6", 9);
	add("Review Changes\xE2\x80\xA6", 7);
	add("Show Changes\xE2\x80\xA6", 6);
	add("Rename\xE2\x80\xA6", 2);
	add("Add Folder\xE2\x80\xA6", 3);
	if (w.roots.size() > 1) add("Remove Folder\xE2\x80\xA6", 4);
	Rmenu_add_separator(menu_);
	add("Stop Workspace", 8); // every bot at work in it
	add("Close Workspace", 5);
	Rmenu_open(menu_, app_.window(), x, y);
}

void WorkspacesPanel::rename_row(size_t index, bool inline_field) {
	if (index >= list_.items.size()) return;
	const wslist::Entry w = list_.items[index];
	const Rid label = index < rows_.size() && Rwidget_is_valid(rows_[index]) ? Rwidget_find(rows_[index], "workspace.title") : R_INVALID_ID;
	if (inline_field && label != R_INVALID_ID) {
		session::InlineRename::shared().begin(label, w.name, [this, id = w.id, shown = w.name](std::optional<std::string> text) {
			if (text && wslist::clean_name(*text) != shown) rename(id, *text);
			else rebuild_rows(); // the list waited while the field was open
		});
		return;
	}
	if (const auto text = prompt_text(app_.window(), "Rename Workspace", "The workspace's name (empty: Workspace N)", w.name)) rename(w.id, *text);
}

// ---- every session of a workspace (its row's double-click) ----

namespace {
// "just now", "5 min ago", "3 h ago", "2 days ago"
std::string ago(int64_t when, int64_t now) {
	if (when <= 0) return {};
	const int64_t s = std::max<int64_t>(0, now - when);
	if (s < 60) return "just now";
	if (s < 3600) return std::format("{} min ago", s / 60);
	if (s < 86400) return std::format("{} h ago", s / 3600);
	const int64_t d = s / 86400;
	return d == 1 ? "yesterday" : std::format("{} days ago", d);
}
} // namespace

void WorkspacesPanel::show_all_sessions(size_t index) {
	if (index >= list_.items.size()) return;
	const wslist::Entry w = list_.items[index];
	if (!sessions_sheet_) {
		const Rid find_bar = app_.widget("findwidget");
		const Rid overlay = find_bar != R_INVALID_ID ? Rwidget_get_parent(find_bar) : R_INVALID_ID;
		if (overlay == R_INVALID_ID) return;
		sessions_sheet_ = std::make_unique<ModalPanel>(overlay, files::generic(app_.ui_dir()), "Sessions", "chat", "wssessions.content");
		sessions_sheet_->set_size_policy("workspace-sessions", 0.42f, 0.6f);
		const std::string xml = R"(<ScrollBox Slot.Fill="1"><VBox Name="wssessions.list" Spacing="1" Slot.Padding="6,4,6,6"/></ScrollBox>)";
		const Rid root = Rwidget_create_from_xml(xml.c_str(), xml.size());
		if (root == R_INVALID_ID) return;
		Rwidget_add_child(sessions_sheet_->content(), root);
		Rslot_set_fill(root, 1.0f);
		sessions_list_ = find_widget(root, "wssessions.list");
	}
	if (sessions_list_ == R_INVALID_ID) return;
	sessions_ws_ = w.id;
	// its sessions, newest first (the ones it holds, open or not)
	std::vector<const session::SessionRecord*> mine;
	for (const session::SessionRecord& r : app_.sessions().records()) {
		if (workspace_of(r) == w.id) mine.push_back(&r);
	}
	std::stable_sort(mine.begin(), mine.end(), [](const auto* a, const auto* b) {
		return std::max(a->updated, a->started) > std::max(b->updated, b->started);
	});
	Rwidget_clear_children(sessions_list_);
	session_keys_.clear();
	const int64_t now = static_cast<int64_t>(std::time(nullptr));
	if (mine.empty()) {
		const std::string xml = R"(<Label Class="dim" FontSize="12" Wrap="true" Slot.Padding="6,6">No AI session in this workspace yet.</Label>)";
		if (const Rid hint = Rwidget_create_from_xml(xml.c_str(), xml.size()); hint != R_INVALID_ID) Rwidget_add_child(sessions_list_, hint);
	}
	for (const session::SessionRecord* r : mine) {
		const char* dot = r->status == session::Status::Waiting ? "t-amber" : r->status == session::Status::Working ? "t-emerald" : "dim";
		std::string line = engine::Registry::get().engine(r->engine.empty() ? std::string("claude") : r->engine).name();
		if (!r->agent.empty()) line += " \xC2\xB7 " + app_.team().who(r->agent).name;
		if (r->status == session::Status::Working) line += " \xC2\xB7 working";
		else if (r->status == session::Status::Waiting) line += " \xC2\xB7 needs you";
		if (const std::string when = ago(std::max(r->updated, r->started), now); !when.empty()) line += " \xC2\xB7 " + when;
		std::string title = session::shown_title(*r);
		if (title.empty()) title = "Untitled session";
		const std::string xml = std::format(
			R"(<Button Style="Flat" Class="navrow" Tooltip="Open this session in a tab"><HBox Spacing="6" Slot.Padding="4,3">
				<Label Class="{}" FontSize="12" Slot.VAlign="Center">{}</Label>
				<VBox Slot.Fill="1" Spacing="0">
					<Label FontSize="13" Wrap="false">{}</Label>
					<Label Class="muted" FontSize="11" Wrap="false">{}</Label>
				</VBox>
			</HBox></Button>)",
			dot, "\xE2\x97\x8F", escape_xml(title), escape_xml(line));
		const Rid row = Rwidget_create_from_xml(xml.c_str(), xml.size());
		if (row == R_INVALID_ID) continue;
		Rwidget_add_child(sessions_list_, row);
		session_keys_.push_back(r->key);
		Rwidget_set_user_handle(row, &session_keys_.back());
		Rbutton_set_clicked_callback(row, &WorkspacesPanel::on_session_clicked, this);
	}
	sessions_sheet_->set_title(w.name + " \xC2\xB7 Sessions");
	sessions_sheet_->set_badge(std::to_string(mine.size()));
	sessions_sheet_->open();
}

void WorkspacesPanel::on_session_clicked(Rid button, void* user_data) {
	auto* self = static_cast<WorkspacesPanel*>(user_data);
	const auto* key = static_cast<const std::string*>(Rwidget_get_user_handle(button));
	if (!key) return;
	post_ui([self, key = *key] {
		if (self->sessions_sheet_) self->sessions_sheet_->close();
		// its workspace in front first: the tab opens there (a session opened belongs to the one shown)
		if (self->sessions_ws_ != self->list_.active && !self->activate(self->sessions_ws_)) return;
		self->app_.sessions().open_session(key);
	});
}

// ---- what the menu does ----

void WorkspacesPanel::rename(const std::string& id, const std::string& text) {
	if (!wslist::rename(list_, id, text)) return;
	const wslist::Entry* e = list_.find(id);
	// a saved workspace keeps its name in its .ced-workspace file too
	if (e && !e->file.empty() && !session::is_session_workspace(e->file)) {
		if (auto wf = WorkspaceFile::load(e->file)) {
			wf->name = e->custom ? e->name : std::string();
			wf->save(e->file);
		}
	}
	save_soon();
	rebuild_rows();
	app_.refresh_chrome();
	if (e) app_.status("Workspace: {}", e->name);
}

bool WorkspacesPanel::set_board_state(const std::string& id, const std::string& stage, const std::string& from, bool pinned) {
	wslist::Entry* e = list_.find(id);
	if (!e) return false;
	const std::string kept_from = stage.empty() ? std::string() : from;
	if (e->stage == stage && e->stage_from == kept_from && e->pinned == pinned) return false;
	e->stage = stage;
	e->stage_from = kept_from;
	e->pinned = pinned;
	save_soon();
	return true;
}

void WorkspacesPanel::stop(const std::string& id) {
	const wslist::Entry* e = list_.find(id);
	if (!e) return;
	const std::string shown = e->name;
	if (held_elsewhere(id)) return app_.status("{} is open in another Odin window: stop it there.", shown);
	const size_t n = app_.sessions().stop_sessions_of(id);
	std::fprintf(stderr, "[test] workspaces: stopped %zu in %s\n", n, id.c_str());
	update_activity();
	if (n == 0) app_.status("{}: nothing is running.", shown);
	else app_.status("{}: {} stopped. The conversations are kept, your next message resumes them.", shown, n == 1 ? std::string("1 session") : std::format("{} sessions", n));
}

void WorkspacesPanel::close(const std::string& id, bool ask) {
	const wslist::Entry* e = list_.find(id);
	if (!e) return;
	const std::string shown = e->name;
	if (held_elsewhere(id)) {
		app_.status("{} is open in another Odin window: close it there.", shown);
		std::fprintf(stderr, "[test] workspaces: close refused, %s is open in another window\n", id.c_str());
		return;
	}
	const wslist::Activity act = app_.sessions().activity_of(id);
	if (act.sessions > 0 && ask && !testing_ && !confirm(app_.window(), "Close Workspace",
			std::format("Close {}? Its {} AI session{} stop{} (they stay in the history, to resume later).", shown, act.sessions,
				act.sessions == 1 ? "" : "s", act.sessions == 1 ? "s" : "")))
		return;
	if (id == list_.active) {
		// the window shows another one first (none: no folder)
		const int at = list_.index_of(id);
		std::string next;
		if (list_.items.size() > 1) next = list_.items[static_cast<size_t>(at + 1 < static_cast<int>(list_.items.size()) ? at + 1 : at - 1)].id;
		if (!next.empty()) {
			if (!activate(next)) return;
		} else if (app_.workspace().has_folder()) {
			app_.session().save_tabs(app_.workspace().tabs_key());
			app_.workspace().close_folder();
			if (app_.workspace().has_folder()) return; // unsaved work kept
		}
	}
	app_.sessions().close_sessions_of(id);
	// its sessions stay resumable (the resume picker) but no workspace lists them: not another
	// workspace's "From This Folder" either
	const size_t archived = app_.sessions().archive_sessions_of(id);
	wslist::remove(list_, id);
	if (list_.active.empty()) applied_ = false;
	forget_files(id);
	std::fprintf(stderr, "[test] workspaces: closed %s (%zu session(s) archived)\n", id.c_str(), archived);
	refresh_repos();
	save_soon();
	update_activity();
	rebuild_rows();
	app_.refresh_chrome();
	app_.status("Closed {}", shown);
}

void WorkspacesPanel::forget_files(const std::string& id) {
	app_.session().forget_tabs(fs::path("odin-workspace:" + id));
	app_.workspace_changes().forget_workspace(id);
	scope::forget_workspace(files::config_dir(), id);
	activity_.erase(id);
	repos_.erase(id);
	let_go(id);
	std::error_code error;
	fs::remove(workspace_lock(id), error);
}

void WorkspacesPanel::add_folder(const std::string& id) {
	app_.workspace().ask_path(Workspace::Ask::Folder, "Add a folder to the workspace", [this, id](fs::path folder) {
		if (folder.empty()) return;
		if (id == list_.active && applied_) {
			app_.workspace().add_folder(folder); // the explorer follows; the entry with it
			return;
		}
		if (wslist::add_root(list_, id, files::generic(folder))) {
			refresh_repos();
			save_soon();
			rebuild_rows();
		}
	});
}

void WorkspacesPanel::remove_folder(const std::string& id, float x, float y) {
	const wslist::Entry* e = list_.find(id);
	if (!e || e->roots.size() < 2) return;
	if (menu_ != R_INVALID_ID) Rwidget_destroy(menu_);
	menu_ = Rwidget_create(R_WIDGET_MENU);
	struct Pick {
		WorkspacesPanel* self;
		std::string id;
	};
	static Pick pick;
	pick = { this, id };
	for (size_t i = 0; i < e->roots.size(); ++i) {
		const Rid item = Rmenu_add_item(menu_, ("Remove " + e->roots[i]).c_str());
		Rwidget_set_user_handle(item, reinterpret_cast<void*>(static_cast<uintptr_t>(i)));
		Rmenu_item_set_clicked_callback(item, [](Rid item, void* user_data) {
			const Pick p = *static_cast<Pick*>(user_data);
			const auto index = reinterpret_cast<uintptr_t>(Rwidget_get_user_handle(item));
			post_ui([p, index] {
				WorkspacesPanel* self = p.self;
				if (p.id == self->list_.active && self->applied_) {
					self->app_.workspace().remove_folder(static_cast<size_t>(index));
					return;
				}
				const wslist::Entry* e = self->list_.find(p.id);
				const std::vector<std::string> before = e ? e->roots : std::vector<std::string>();
				if (wslist::remove_root(self->list_, p.id, static_cast<size_t>(index))) {
					if (const wslist::Entry* now = self->list_.find(p.id)) self->roots_left(p.id, before, now->roots);
					self->refresh_repos();
					self->save_soon();
					self->rebuild_rows();
				}
			});
		}, &pick);
	}
	Rmenu_open(menu_, app_.window(), x, y);
}

// ---- tests ----

void WorkspacesPanel::test(const std::string& what) {
	auto nth = [this](const std::string& n) -> std::string {
		const size_t i = static_cast<size_t>(std::atoi(n.c_str()));
		return i < list_.items.size() ? list_.items[i].id : std::string();
	};
	if (what.starts_with("bots:")) { // the bots under the rows (workspace/workspace_bots)
		bots_->test(what.substr(5));
		return;
	}
	if (what.starts_with("bench:")) { // the rows rebuilt n times: the folders' existence on disk (before) / cached (now)
		const int n = std::max(1, std::atoi(what.substr(6).c_str()));
		using clock = std::chrono::steady_clock;
		size_t sink = 0;
		const auto t0 = clock::now();
		for (int i = 0; i < n; ++i)
			for (const wslist::Entry& w : list_.items) sink += wslist::missing_roots(w, root_exists).size();
		const auto t1 = clock::now();
		for (int i = 0; i < n; ++i)
			for (const wslist::Entry& w : list_.items) sink += wslist::missing_roots(w, [this](const std::string& r) { return cached_exists(r); }).size();
		const auto t2 = clock::now();
		for (int i = 0; i < n; ++i) rebuild_rows();
		const auto t3 = clock::now();
		auto us = [n](auto a, auto b) { return std::chrono::duration<double, std::micro>(b - a).count() / n; };
		std::fprintf(stderr, "[bench] rows: %zu workspaces: folder checks on disk %.1f us, cached %.1f us; whole rebuild (cached) %.1f us [%zu]\n",
			list_.items.size(), us(t0, t1), us(t1, t2), us(t2, t3), sink);
		return;
	}
	if (what == "dump") {
		std::fprintf(stderr, "workspaces: active=%s name=\"%s\" owner=%d applied=%d\n", list_.active.c_str(), name().c_str(), owner_ ? 1 : 0, applied_ ? 1 : 0);
		for (const wslist::Entry& w : list_.items) {
			const auto it = activity_.find(w.id);
			const wslist::Activity act = it == activity_.end() ? wslist::Activity{} : it->second;
			std::string keys;
			for (const std::string& k : w.sessions) keys += (keys.empty() ? "" : ",") + k;
			std::string roots;
			for (const std::string& r : w.roots) roots += (roots.empty() ? "" : ",") + r + (root_exists(r) ? "" : "(missing)");
			std::fprintf(stderr, "workspaces: row \"%s\" %s | %s | tabs=[%s] front=%s%s roots=[%s]\n", w.name.c_str(), wslist::folders_line(w).c_str(),
				wslist::sessions_line(act).c_str(), keys.c_str(), w.front.c_str(), w.id == list_.active ? " (active)" : "", roots.c_str());
		}
		std::string docs;
		for (const auto& doc : app_.docs().all())
			if (!doc->untitled()) docs += (docs.empty() ? "" : ",") + doc->path().filename().string();
		std::fprintf(stderr, "workspaces: docs=[%s]\n", docs.c_str());
		for (const Sessions::SessionRow& r : app_.sessions().explorer_sessions(50))
			std::fprintf(stderr, "workspaces: ai-sessions row \"%s\" %s%s%s\n", r.title.c_str(), r.folder.c_str(), r.open ? " (open)" : "", r.loose ? " (from folder)" : "");
	} else if (what == "sync") { // as when the window comes forward again
		sync();
	} else if (what == "window-folders") {
		std::string out;
		for (const WorkspaceRoot& r : app_.workspace().roots().list()) out += (out.empty() ? "" : ",") + files::generic(r.path);
		std::fprintf(stderr, "workspaces: window folders=[%s]\n", out.c_str());
	} else if (what.starts_with("rename:")) {
		if (!list_.active.empty()) rename(list_.active, what.substr(7));
	} else if (what.starts_with("click:")) {
		if (const std::string id = nth(what.substr(6)); !id.empty()) activate(id);
	} else if (what.starts_with("menu:")) {
		int width = 0, height = 0;
		Rwindow_get_size(app_.window(), &width, &height);
		open_menu(static_cast<size_t>(std::atoi(what.substr(5).c_str())), 120.0f, static_cast<float>(height) * 0.45f);
	} else if (what.starts_with("new:")) {
		new_workspace(fs::path(what.substr(4)), {}, false);
	} else if (what.starts_with("open:")) {
		new_workspace(fs::path(what.substr(5)), {}, false);
	} else if (what.starts_with("add:")) {
		if (applied_) app_.workspace().add_folder(fs::path(what.substr(4)));
	} else if (what.starts_with("remove-folder:")) { // the shown workspace's folder n taken out (its menu's "Remove <folder>")
		const size_t n = static_cast<size_t>(std::atoi(what.substr(14).c_str()));
		if (applied_) app_.workspace().remove_folder(n);
	} else if (what.starts_with("stop:")) {
		if (const std::string id = nth(what.substr(5)); !id.empty()) stop(id);
	} else if (what.starts_with("close:")) {
		testing_ = true; // no dialog: the test's answer is yes
		if (const std::string id = nth(what.substr(6)); !id.empty()) close(id);
		testing_ = false;
	}
}

void WorkspacesPanel::set_bots_open(const std::string& id, int open) {
	wslist::Entry* e = list_.find(id);
	if (!e || e->bots == open) return;
	e->bots = open;
	save_soon();
	rebuild_rows();
}

} // namespace ed
