#include "workspace/workspace_manager.hpp"

#include "app/editor_app.hpp"
#include "core/crash.hpp"
#include "core/files.hpp"
#include "core/log.hpp"
#include "core/modal_panel.hpp"
#include "core/process.hpp"
#include "core/rich_list.hpp"
#include "core/ui_kit.hpp"
#include "remote/target.hpp"
#include "session/session_history.hpp"
#include "session/session_model.hpp"
#include "session/sessions.hpp"
#include "workspace/change_ledger.hpp"
#include "workspace/size_treemap.hpp"
#include "workspace/workspace_list.hpp"
#include "workspace/workspaces_panel.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <thread>

namespace ed {

namespace {

// a kept size older than this is walked again when the table opens (Refresh: all of them now)
constexpr int64_t kMaxAge = 15LL * 60 * 1000;

// the table's columns (line 1 and line 2 alike, the header too)
constexpr float kCheckW = 18.0f, kRepoW = 170.0f, kActiveW = 96.0f, kSessionsW = 84.0f, kChangesW = 92.0f, kSizeW = 80.0f, kStateW = 96.0f;

int64_t now_ms() {
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

fs::path cache_file() { return files::config_dir() / "workspace-sizes.json"; }

bool local_root(const std::string& r) { return !r.empty() && !remote::is_uri(r) && fs::path(r).is_absolute(); }

std::vector<std::string> local_roots(const std::vector<std::string>& roots) {
	std::vector<std::string> out;
	for (const std::string& r : roots)
		if (local_root(r)) out.push_back(wslist::normal(r));
	return out;
}

// the home folder as "~"
std::string pretty(const std::string& path) {
	const std::string home = files::generic(files::home());
	if (!home.empty() && path.size() >= home.size() && path.compare(0, home.size(), home) == 0) return "~" + path.substr(home.size());
	return path;
}

std::string input_text(Rid input) {
	const char* raw = input != R_INVALID_ID ? Rtext_input_get_text(input) : nullptr;
	return raw ? std::string(raw) : std::string();
}

uint64_t size_of(const fs::path& p) {
	std::error_code ec;
	if (p.empty()) return 0;
	const uint64_t s = fs::file_size(p, ec);
	return ec ? 0 : s;
}

std::string base_name(const std::string& path) {
	const size_t slash = path.find_last_of('/');
	return slash == std::string::npos || slash + 1 == path.size() ? path : path.substr(slash + 1);
}

std::string reveal_label() {
#ifdef __APPLE__
	return "Reveal in Finder";
#elif defined(_WIN32)
	return "Show in Explorer";
#else
	return "Show in File Manager";
#endif
}

struct Space {
	std::string id;
	std::vector<std::string> roots;
};

// a workspace's folders as written and as the file system has them (a worktree is inside one of either)
std::vector<std::string> anchors(const std::vector<std::string>& locals, const WorkspaceManager::Facts* f) {
	std::vector<std::string> out = locals;
	if (f) out.insert(out.end(), f->canonical.begin(), f->canonical.end());
	return out;
}

bool inside_any(const std::vector<std::string>& roots, const std::string& path) {
	return std::any_of(roots.begin(), roots.end(), [&](const std::string& r) { return wssize::inside(r, path); });
}

// what the table says of each workspace besides the sizes (a worker: small files, git's HEAD)
std::map<std::string, WorkspaceManager::Facts> read_facts(const std::vector<Space>& spaces, const fs::path& config) {
	std::map<std::string, WorkspaceManager::Facts> out;
	const std::vector<session::SessionRecord> records = session::load_records(config / "claude" / "sessions.tsv");
	std::atomic<bool> never{ false };
	for (const Space& s : spaces) {
		WorkspaceManager::Facts f;
		const std::vector<std::string> locals = local_roots(s.roots);
		std::error_code ec;
		for (const std::string& r : locals)
			if (!fs::exists(fs::path(r), ec)) f.missing = true;
		if (!locals.empty() && !f.missing) f.branch = session::head_branch(fs::path(locals.front()));
		for (const std::string& r : locals) {
			const fs::path c = fs::weakly_canonical(fs::path(r), ec);
			if (!ec) f.canonical.push_back(wslist::normal(files::generic(c)));
		}
		std::set<std::string> transcripts; // two records may name the same file: counted once
		for (const session::SessionRecord& rec : records) {
			if (rec.workspace != s.id) continue;
			++f.sessions;
			if (!rec.transcript.empty()) {
				const fs::path t(rec.transcript);
				transcripts.insert(files::generic(t));
				// the engine sessions it had before (an engine switch, Continue fresh): their transcripts beside it
				for (const std::string& past : rec.past_ids) transcripts.insert(files::generic(t.parent_path() / (past + ".jsonl")));
			}
			f.history += size_of(session::history_file(config, rec.key));
		}
		for (const std::string& t : transcripts) f.transcripts += size_of(fs::path(t));
		std::string text;
		const fs::path ledger = config / "workspace-changes" / (s.id + ".json");
		if (files::read(ledger, text)) {
			f.ledger += text.size();
			if (const auto l = wsledger::parse(text)) {
				f.changes = static_cast<int>(l->files.size());
				for (const wsledger::Entry& e : l->files)
					if (e.viewed.empty()) ++f.unreviewed;
			}
		}
		f.ledger += wssize::scan(config / "workspace-changes" / s.id, never).bytes; // its baselines
		std::set<std::string> wts;
		for (const std::string& r : locals)
			if (const auto g = wssize::git_dir_of(fs::path(r)))
				for (std::string& w : wssize::linked_worktrees(*g)) wts.insert(std::move(w));
		for (const std::string& r : anchors(locals, &f))
			for (auto it = wts.begin(); it != wts.end();) it = wslist::same_path(*it, r) ? wts.erase(it) : std::next(it);
		f.worktrees.assign(wts.begin(), wts.end());
		out[s.id] = std::move(f);
	}
	return out;
}

} // namespace

WorkspaceManager::WorkspaceManager(EditorApp& app) : Module(app) {}

WorkspaceManager::~WorkspaceManager() {
	*alive_ = false;
	if (job_) job_->cancel = true;
}

void WorkspaceManager::init() {
	app_.commands().add("workspace.manage", "Workspace: Manage Workspaces\xE2\x80\xA6", "", [this] { show(); });
}

void WorkspaceManager::shutdown() {
	cancel_scan();
	*alive_ = false;
}

bool WorkspaceManager::build() {
	if (modal_) return root_ != R_INVALID_ID;
	const Rid find = app_.widget("findwidget");
	const Rid overlay = find != R_INVALID_ID ? Rwidget_get_parent(find) : R_INVALID_ID;
	if (overlay == R_INVALID_ID) return false;
	modal_ = std::make_unique<ModalPanel>(overlay, files::generic(app_.ui_dir()), "Workspaces", "folder", "wsman.content");
	modal_->set_size_policy("workspace-manager", 0.80f, 0.86f);
	root_ = Rwidget_create_from_xml_file(files::generic(app_.ui_dir() / "panels" / "workspace_manager.xml").c_str());
	if (root_ == R_INVALID_ID) return false;
	Rwidget_add_child(modal_->content(), root_);
	Rslot_set_fill(root_, 1.0f);
	filter_ = find_widget(root_, "wsman.filter");
	sort_box_ = find_widget(root_, "wsman.sort");
	count_ = find_widget(root_, "wsman.count");
	updated_ = find_widget(root_, "wsman.updated");
	refresh_ = find_widget(root_, "wsman.refresh");
	back_ = find_widget(root_, "wsman.back");
	more_ = find_widget(root_, "wsman.more");
	map_title_ = find_widget(root_, "wsman.map.title");
	map_hint_ = find_widget(root_, "wsman.map.hint");
	side_title_ = find_widget(root_, "wsman.side.title");
	side_sub_ = find_widget(root_, "wsman.side.sub");
	stat_total_ = find_widget(root_, "wsman.stat.total");
	stat_worktrees_ = find_widget(root_, "wsman.stat.worktrees");
	stat_sessions_ = find_widget(root_, "wsman.stat.sessions");
	stat_count_ = find_widget(root_, "wsman.stat.count");
	open_ = find_widget(root_, "wsman.open");
	close_ = find_widget(root_, "wsman.close");
	reveal_ = find_widget(root_, "wsman.reveal");
	if (reveal_ != R_INVALID_ID) Rbutton_set_text(reveal_, reveal_label().c_str());

	auto place = [this](const char* box_name, Rid child) {
		if (const Rid box = find_widget(root_, box_name); box != R_INVALID_ID) {
			Rwidget_add_child(box, child);
			Rslot_set_fill(child, 1.0f);
		}
	};
	list_ = std::make_unique<RichList>();
	list_->set_empty_text("No workspace matches.");
	place("wsman.list", list_->widget());
	head_ = std::make_unique<RichList>();
	place("wsman.head", head_->widget());
	Rwidget_set_focusable(head_->widget(), R_FALSE);
	side_ = std::make_unique<RichList>();
	side_->set_empty_text("Nothing sized yet.");
	place("wsman.side", side_->widget());
	map_ = std::make_unique<SizeTreemap>();
	map_->set_empty_text("Sizing\xE2\x80\xA6");
	place("wsman.map", map_->widget());

	list_->on_activate = [this](int) { post_ui([this] { open_selected(); }); };
	list_->on_click = [this](int index) { select_row(index, Rwindow_get_modifiers(app_.window())); };
	list_->on_action = [this](int index, const std::string& action) {
		if (action == "check") post_ui([this, index] { toggle_check(index); });
	};
	list_->on_select = [this](int) { fill_header(); };
	list_->on_key = [this](const REvent& e) {
		if (e.key == R_KEY_SPACE) {
			toggle_check(list_->selected());
			return true;
		}
		return false;
	};
	head_->on_select = [this](int) { head_->select(-1); };
	side_->on_activate = [this](int index) {
		if (!zoom_.empty() || index < 0 || static_cast<size_t>(index) >= side_items_.size()) return;
		const std::string id = side_items_[static_cast<size_t>(index)].key;
		post_ui([this, id] { zoom(id); });
	};
	side_->on_click = side_->on_activate;
	map_->on_click = [this](const std::string& key) {
		if (zoom_.empty()) post_ui([this, key] { zoom(key); });
	};

	auto on_button = [](Rid button, void* user_data) {
		auto* self = static_cast<WorkspaceManager*>(user_data);
		post_ui([self, button] {
			if (button == self->refresh_) self->start_scan(true);
			else if (button == self->back_) self->zoom({});
			else if (button == self->more_) {
				self->side_limit_ += 20;
				self->fill_map();
			} else if (button == self->open_) self->open_selected();
			else if (button == self->close_) self->close_selected(true);
			else if (button == self->reveal_) self->reveal_selected();
		});
	};
	for (Rid b : { refresh_, back_, more_, open_, close_, reveal_ })
		if (b != R_INVALID_ID) Rbutton_set_clicked_callback(b, on_button, this);

	if (sort_box_ != R_INVALID_ID) {
		for (wsman::Sort s : wsman::sorts()) Rcombo_box_add_item(sort_box_, std::string(wsman::sort_label(s)).c_str());
		Rcombo_box_set_changed_callback(sort_box_, [](Rid, int index, void* user_data) {
			auto* self = static_cast<WorkspaceManager*>(user_data);
			if (self->filling_ || index < 0 || static_cast<size_t>(index) >= wsman::sorts().size()) return;
			self->sort_ = wsman::sorts()[static_cast<size_t>(index)];
			post_ui([self] {
				self->rebuild();
				self->fill();
			});
		}, this);
	}
	if (filter_ != R_INVALID_ID) {
		Rtext_input_set_changed_callback(filter_, [](Rid, const char*, void* user_data) {
			auto* self = static_cast<WorkspaceManager*>(user_data);
			if (self->filling_) return;
			self->rebuild();
			self->fill();
		}, this);
		// the arrows move the table from the filter, Enter opens
		Rwidget_set_event_callback(filter_, [](Rid, const REvent* event, void* user_data) -> int {
			auto* self = static_cast<WorkspaceManager*>(user_data);
			if (event->type != R_EVENT_KEY_DOWN || !self->list_) return R_FALSE;
			if (event->key == R_KEY_UP || event->key == R_KEY_DOWN) {
				const int count = static_cast<int>(self->list_->size());
				if (count > 0) self->list_->select(std::clamp(self->list_->selected() + (event->key == R_KEY_UP ? -1 : 1), 0, count - 1), true);
				return R_TRUE;
			}
			if (event->key == R_KEY_ENTER || event->key == R_KEY_KP_ENTER) {
				post_ui([self] { self->open_selected(); });
				return R_TRUE;
			}
			return R_FALSE;
		}, this);
	}
	modal_->on_open = [this] {
		if (filter_ != R_INVALID_ID) Rwidget_focus(filter_);
	};
	modal_->on_close = [this] {
		cancel_scan();
		activity_timer_.cancel();
	};
	return true;
}

void WorkspaceManager::show() {
	if (!build()) return;
	filling_ = true;
	if (filter_ != R_INVALID_ID) Rtext_input_set_text(filter_, "");
	if (sort_box_ != R_INVALID_ID) {
		const auto& all = wsman::sorts();
		const auto at = std::find(all.begin(), all.end(), sort_);
		Rcombo_box_set_selected(sort_box_, static_cast<int>(at - all.begin()));
	}
	filling_ = false;
	zoom_.clear();
	side_limit_ = 12;
	// checked rows of workspaces gone meanwhile go
	for (auto it = checked_.begin(); it != checked_.end();) it = app_.workspaces().list().find(*it) ? std::next(it) : checked_.erase(it);
	rebuild();
	fill();
	if (list_->selected() < 0) {
		const std::string& active = app_.workspaces().active_id();
		if (!active.empty()) list_->select_key(active);
		if (list_->selected() < 0 && list_->size() > 0) list_->select(0);
	}
	modal_->open();
	start_scan(false);
	// the sessions' activity (working, needs you) and the "ago" times move while it is open
	activity_timer_.start(2.0, true, [this] {
		if (!modal_ || !modal_->visible()) return;
		rebuild();
		fill();
	});
	std::fprintf(stderr, "wsmanage: shown (%zu workspaces)\n", all_.size());
}

// ---------------------------------------------------------------------------
//  The walk
// ---------------------------------------------------------------------------

void WorkspaceManager::cancel_scan() {
	if (job_) job_->cancel = true;
	job_.reset();
	progress_timer_.cancel();
	if (cache_dirty_) save_cache();
}

void WorkspaceManager::start_scan(bool force) {
	cancel_scan();
	auto job = std::make_shared<Job>();
	job->force = force;
	job_ = job;
	std::vector<Space> spaces;
	for (const wslist::Entry& e : app_.workspaces().list().items) spaces.push_back({ e.id, e.roots });
	const fs::path config = files::config_dir();
	const bool load = !cache_loaded_;
	wssize::Cache cache = cache_;
	auto alive = alive_;
	progress_timer_.start(0.25, true, [this] { update_progress(); });
	update_progress();
	std::fprintf(stderr, "wsmanage: scan started (%s)\n", force ? "refresh" : "stale only");
	std::thread([this, job, spaces, config, load, cache, alive]() mutable {
		crash::guarded("workspace sizes", [&] {
			// the sizes kept from before, shown at once
			if (load) {
				std::string text;
				if (files::read(config / "workspace-sizes.json", text))
					if (auto parsed = wssize::parse(text)) cache = std::move(*parsed);
				post_ui([this, alive, cache] {
					if (!*alive || cache_loaded_) return;
					for (const auto& [path, d] : cache.dirs) cache_.dirs.emplace(path, d);
					cache_loaded_ = true;
					rebuild();
					fill();
				});
			}
			if (job->cancel) return;
			auto facts = read_facts(spaces, config);
			std::vector<std::string> queue;
			auto enqueue = [&queue](const std::string& p) {
				if (std::find(queue.begin(), queue.end(), p) == queue.end()) queue.push_back(p);
			};
			for (const Space& s : spaces)
				for (const std::string& r : local_roots(s.roots)) enqueue(r);
			for (const auto& [id, f] : facts)
				for (const std::string& w : f.worktrees) enqueue(w);
			post_ui([this, alive, job, facts = std::move(facts)]() mutable {
				if (!*alive || job_ != job) return;
				facts_ = std::move(facts);
				facts_read_ = true;
				rebuild();
				fill();
			});
			const int64_t now = now_ms();
			for (size_t i = 0; i < queue.size() && !job->cancel; ++i) {
				const std::string path = queue[i];
				const auto kept = cache.dirs.find(path);
				if (!job->force && kept != cache.dirs.end() && wssize::fresh(kept->second, now, kMaxAge)) {
					for (const std::string& w : kept->second.worktrees) enqueue(w);
					continue;
				}
				{
					std::lock_guard lock(job->mutex);
					job->current = path;
				}
				job->bytes = 0;
				wssize::DirSize d = wssize::scan(fs::path(path), job->cancel, [&job](uint64_t b) { job->bytes = b; });
				if (!d.complete || job->cancel) break; // a part only: not kept
				d.at = now_ms();
				for (const std::string& w : d.worktrees) enqueue(w);
				cache.dirs[path] = d;
				post_ui([this, alive, job, path, d = std::move(d)]() mutable {
					if (!*alive) return;
					cache_.dirs[path] = std::move(d); // kept even when a newer walk started meanwhile
					cache_dirty_ = true;
					if (job_ != job) return;
					rebuild();
					fill();
				});
			}
			post_ui([this, alive, job] {
				if (!*alive) return;
				scan_done(job);
			});
		});
	}).detach();
}

void WorkspaceManager::scan_done(const std::shared_ptr<Job>& job) {
	const bool cancelled = job->cancel.load();
	if (job_ == job) {
		job_.reset();
		progress_timer_.cancel();
	}
	if (cache_dirty_) save_cache();
	std::fprintf(stderr, "wsmanage: scan %s\n", cancelled ? "cancelled" : "done");
	if (modal_ && modal_->visible()) {
		rebuild();
		fill();
	}
}

void WorkspaceManager::save_cache() {
	cache_dirty_ = false;
	// only the folders some workspace still has, or worktrees of them, are kept
	std::set<std::string> wanted;
	for (const wslist::Entry& e : app_.workspaces().list().items)
		for (const std::string& r : local_roots(e.roots)) {
			wanted.insert(r);
			if (const auto it = cache_.dirs.find(r); it != cache_.dirs.end())
				for (const std::string& w : it->second.worktrees) wanted.insert(w);
		}
	for (const auto& [id, f] : facts_)
		for (const std::string& w : f.worktrees) wanted.insert(w);
	wssize::Cache keep;
	for (const auto& [path, d] : cache_.dirs)
		if (wanted.count(path)) keep.dirs[path] = d;
	const std::string text = wssize::to_json(keep).dump();
	const fs::path file = cache_file();
	run_async([file, text] { files::write(file, text); });
}

void WorkspaceManager::update_progress() {
	if (updated_ == R_INVALID_ID) return;
	if (job_) {
		std::string current;
		{
			std::lock_guard lock(job_->mutex);
			current = job_->current;
		}
		set_text(updated_, current.empty() ? std::string("Reading the workspaces\xE2\x80\xA6")
		                                   : std::format("Sizing {}\xE2\x80\xA6 {}", pretty(current), wssize::human(job_->bytes.load())));
		return;
	}
	// the oldest walk the totals come from
	int64_t oldest = 0;
	for (const wsman::Row& r : all_)
		for (const std::string& p : local_roots(r.roots))
			if (const auto it = cache_.dirs.find(p); it != cache_.dirs.end() && (oldest == 0 || it->second.at < oldest)) oldest = it->second.at;
	if (oldest == 0) set_text(updated_, "Not sized yet");
	else {
		std::string when = wsman::ago(oldest, now_ms());
		if (!when.empty()) when[0] = static_cast<char>(std::tolower(static_cast<unsigned char>(when[0])));
		set_text(updated_, "Updated " + when);
	}
}

// ---------------------------------------------------------------------------
//  Rows
// ---------------------------------------------------------------------------

int WorkspaceManager::color_of(const std::string& id) const {
	const int at = app_.workspaces().list().index_of(id);
	return at < 0 ? 0 : at;
}

void WorkspaceManager::rebuild() {
	const wslist::List& list = app_.workspaces().list();
	const auto acts = app_.sessions().activities();
	all_.clear();
	stats_ = {};
	std::vector<std::string> every_root;
	std::set<std::string> every_wt;
	for (const wslist::Entry& e : list.items) {
		wsman::Row r;
		r.id = e.id;
		r.name = e.name;
		r.roots = e.roots;
		r.used = e.used;
		r.active = e.id == list.active;
		if (const auto a = acts.find(e.id); a != acts.end()) {
			r.open = a->second.sessions;
			r.working = a->second.working;
			r.waiting = a->second.waiting;
			r.stuck = a->second.stuck;
		}
		if (const auto f = facts_.find(e.id); f != facts_.end()) {
			r.branch = f->second.branch;
			r.sessions = f->second.sessions;
			r.changes = f->second.changes;
			r.unreviewed = f->second.unreviewed;
			r.missing = f->second.missing;
			r.session_bytes = f->second.transcripts + f->second.history + f->second.ledger;
		}
		const std::vector<std::string> locals = local_roots(e.roots);
		r.sized = true;
		for (const std::string& p : wssize::outermost(locals)) {
			const auto it = cache_.dirs.find(p);
			if (it != cache_.dirs.end()) r.folder_bytes += it->second.bytes;
			else r.sized = false;
			if (job_ && (it == cache_.dirs.end() || job_->force || !wssize::fresh(it->second, now_ms(), kMaxAge))) r.sizing = true;
		}
		std::set<std::string> wts;
		if (const auto f = facts_.find(e.id); f != facts_.end()) wts.insert(f->second.worktrees.begin(), f->second.worktrees.end());
		for (const std::string& p : locals)
			if (const auto it = cache_.dirs.find(p); it != cache_.dirs.end()) wts.insert(it->second.worktrees.begin(), it->second.worktrees.end());
		const auto fit = facts_.find(e.id);
		const std::vector<std::string> homes = anchors(locals, fit != facts_.end() ? &fit->second : nullptr);
		for (const std::string& p : homes)
			for (auto it = wts.begin(); it != wts.end();) it = wslist::same_path(*it, p) ? wts.erase(it) : std::next(it);
		r.worktrees = static_cast<int>(wts.size());
		for (const std::string& w : wts) {
			every_wt.insert(w);
			if (inside_any(homes, w)) continue; // counted in its folders already
			if (const auto it = cache_.dirs.find(w); it != cache_.dirs.end()) r.worktree_bytes += it->second.bytes;
		}
		every_root.insert(every_root.end(), locals.begin(), locals.end());
		stats_.sessions += r.session_bytes;
		all_.push_back(std::move(r));
	}
	for (const std::string& p : wssize::outermost(every_root))
		if (const auto it = cache_.dirs.find(p); it != cache_.dirs.end()) stats_.scanned += it->second.bytes;
	for (const std::string& w : every_wt)
		if (const auto it = cache_.dirs.find(w); it != cache_.dirs.end()) stats_.worktrees += it->second.bytes;
	stats_.workspaces = list.items.size();

	const std::string query = input_text(filter_);
	rows_.clear();
	for (const wsman::Row& r : all_)
		if (wsman::matches(r, query)) rows_.push_back(r);
	wsman::sort_rows(rows_, sort_);
	if (!zoom_.empty() && !list.find(zoom_)) zoom_.clear();
}

void WorkspaceManager::fill() {
	if (!list_) return;
	fill_table();
	fill_map();
	fill_header();
}

void WorkspaceManager::fill_table() {
	using Seg = RichList::Seg;
	using Tone = RichList::Tone;
	auto column = [](std::string text, float width, Tone tone = Tone::Text) {
		Seg s;
		s.text = std::move(text);
		s.width = width;
		s.tone = tone;
		return s;
	};
	// the header: the columns' names, the sorted one in the accent color
	{
		auto title = [this](const char* text, float width, wsman::Sort by) {
			Seg s;
			s.text = text;
			s.width = width;
			s.size = -2.0f;
			s.tone = sort_ == by ? Tone::Accent : Tone::Dim;
			s.bold = sort_ == by;
			return s;
		};
		RichList::Row h;
		h.key = "head";
		Seg check;
		check.width = kCheckW;
		h.line1.push_back(check);
		Seg name = title("NAME", 0.0f, wsman::Sort::Name);
		name.fill = true;
		h.line1.push_back(name);
		h.line1.push_back(title("REPOSITORY", kRepoW, wsman::Sort::Repository));
		h.line1.push_back(title("LAST ACTIVE", kActiveW, wsman::Sort::Active));
		h.line1.push_back(title("SESSIONS", kSessionsW, wsman::Sort::Sessions));
		h.line1.push_back(title("CHANGES", kChangesW, wsman::Sort::Changes));
		h.line1.push_back(title("SIZE", kSizeW, wsman::Sort::Size));
		h.line1.push_back(title("STATE", kStateW, wsman::Sort::State));
		head_->set_rows({ std::move(h) });
		head_->select(-1);
	}
	const int64_t now = now_ms();
	std::vector<RichList::Row> rows;
	rows.reserve(rows_.size());
	for (const wsman::Row& r : rows_) {
		RichList::Row row;
		row.key = r.id;
		const bool checked = checked_.count(r.id) > 0;
		Seg check;
		check.icon = checked ? RichList::Icon::Passed : RichList::Icon::Created;
		check.width = kCheckW;
		check.action = "check";
		check.tip = checked ? "Selected (Space)" : "Select (Space, Mod+click)";
		row.line1.push_back(check);
		Seg name = column(r.name, 0.0f);
		name.fill = true;
		name.bold = true;
		row.line1.push_back(name);
		row.line1.push_back(column(wsman::repository_line(r), kRepoW));
		if (r.active) {
			Seg now_seg = column("This window", kActiveW, Tone::Accent);
			now_seg.tip = "The workspace this window shows";
			row.line1.push_back(now_seg);
		} else {
			row.line1.push_back(column(wsman::ago(r.used, now), kActiveW, Tone::Dim));
		}
		Seg sessions = column(wsman::sessions_line(r), kSessionsW,
			r.waiting > 0 || r.stuck > 0 ? Tone::Warning : r.working > 0 ? Tone::Accent : r.sessions + r.open > 0 ? Tone::Text : Tone::Faint);
		sessions.tip = "Its AI sessions (every one kept in its history), those open now";
		row.line1.push_back(sessions);
		Seg changes = column(wsman::changes_line(r), kChangesW, r.unreviewed > 0 ? Tone::Warning : r.changes > 0 ? Tone::Text : Tone::Faint);
		changes.tip = "Files its sessions and the editor changed (its change ledger), those not reviewed yet";
		row.line1.push_back(changes);
		const uint64_t total = wsman::total(r);
		Seg size = column(r.missing && total == 0 ? std::string("\xE2\x80\x94") : !r.sized && total == 0 ? (r.sizing ? "Sizing\xE2\x80\xA6" : "\xE2\x80\x94") : wssize::human(total), kSizeW,
			r.sized ? Tone::Text : Tone::Faint);
		size.tip = std::format("Folders {} \xC2\xB7 linked worktrees outside them {} \xC2\xB7 session history, transcripts and ledger {}",
			wssize::human(r.folder_bytes), wssize::human(r.worktree_bytes), wssize::human(r.session_bytes));
		row.line1.push_back(size);
		const wsman::Stage stage = wsman::stage_of(r);
		Seg state = column(std::string(wsman::stage_label(stage)), kStateW,
			stage == wsman::Stage::InProgress ? Tone::Accent
			: stage == wsman::Stage::InReview ? Tone::Warning
			: stage == wsman::Stage::Done     ? Tone::Success
			: stage == wsman::Stage::Missing  ? Tone::Danger
			                                  : Tone::Dim);
		state.chip = true;
		row.line1.push_back(state);
		// line 2: the branch, the folder, what it is doing, the size's parts
		Seg blank;
		blank.width = kCheckW;
		row.line2.push_back(blank);
		Seg branch = column(r.branch.empty() ? (r.missing ? "A folder is missing" : "No branch") : r.branch, 0.0f, r.missing ? Tone::Danger : Tone::Dim);
		branch.fill = true;
		branch.size = -1.0f;
		row.line2.push_back(branch);
		Seg where = column(r.roots.empty() ? "No folder" : pretty(r.roots.front()), kRepoW, Tone::Faint);
		where.size = -1.0f;
		std::string all_roots;
		for (const std::string& p : r.roots) all_roots += (all_roots.empty() ? "" : "\n") + pretty(p);
		where.tip = all_roots;
		row.line2.push_back(where);
		Seg empty_active = column("", kActiveW);
		row.line2.push_back(empty_active);
		std::string doing = r.waiting > 0 ? "needs you" : r.stuck > 0 ? "stuck?" : r.working > 0 ? std::format("{} working", r.working) : "";
		Seg doing_seg = column(doing, kSessionsW, r.waiting > 0 || r.stuck > 0 ? Tone::Warning : Tone::Accent);
		doing_seg.size = -1.0f;
		row.line2.push_back(doing_seg);
		row.line2.push_back(column("", kChangesW));
		Seg parts = column(r.worktrees > 0 ? std::format("{} worktree{}", r.worktrees, r.worktrees == 1 ? "" : "s") : "", kSizeW, Tone::Faint);
		parts.size = -1.0f;
		row.line2.push_back(parts);
		row.line2.push_back(column("", kStateW));
		rows.push_back(std::move(row));
	}
	list_->set_rows(std::move(rows));
}

void WorkspaceManager::fill_map() {
	if (!map_) return;
	side_items_.clear();
	std::vector<SizeTreemap::Tile> tiles;
	const wsman::Row* zoomed = nullptr;
	for (const wsman::Row& r : all_)
		if (r.id == zoom_) zoomed = &r;
	if (!zoomed) zoom_.clear();
	set_visible(back_, zoomed != nullptr);
	if (!zoomed) {
		// every workspace shown (the filter applies), its whole size
		for (const wsman::Row& r : rows_) {
			const uint64_t total = wsman::total(r);
			if (total == 0) continue;
			SizeTreemap::Tile t;
			t.key = r.id;
			t.label = r.name;
			t.bytes = total;
			t.color = color_of(r.id);
			t.tip = std::format("{}  \xC2\xB7  {}\nClick to see what it holds", r.name, wssize::human(total));
			tiles.push_back(std::move(t));
			side_items_.push_back({ r.name, total, false, r.id });
		}
		std::stable_sort(side_items_.begin(), side_items_.end(), [](const SideItem& a, const SideItem& b) { return a.bytes > b.bytes; });
		set_text(map_title_, "DISK USAGE");
		set_text(map_hint_, "Click a workspace to zoom in");
		set_text(side_title_, "LARGEST WORKSPACES");
		set_text(side_sub_, std::format("{} in {} workspace{}", wssize::human(stats_.scanned + stats_.sessions), stats_.workspaces,
			stats_.workspaces == 1 ? "" : "s"));
		map_->set_empty_text(job_ ? "Sizing\xE2\x80\xA6" : "Nothing sized yet");
		map_->set_selected(list_ && list_->selected_row() ? list_->selected_row()->key : std::string());
	} else {
		const wsman::Row& r = *zoomed;
		const int color = color_of(r.id);
		const std::vector<std::string> locals = wssize::outermost(local_roots(r.roots));
		const bool several = locals.size() > 1;
		std::vector<SideItem> items;
		for (const std::string& p : locals) {
			const auto it = cache_.dirs.find(p);
			if (it == cache_.dirs.end()) continue;
			uint64_t listed = 0;
			for (const wssize::Item& i : it->second.top) {
				const std::string label = (several ? base_name(p) + "/" : std::string()) + i.name + (i.dir ? "/" : "");
				items.push_back({ label, i.bytes, false, p + "/" + i.name });
				listed += i.bytes;
			}
			if (it->second.bytes > listed) items.push_back({ (several ? base_name(p) + "/" : std::string()) + "Other items", it->second.bytes - listed, false, p + "/*" });
		}
		std::set<std::string> wts;
		if (const auto f = facts_.find(r.id); f != facts_.end()) wts.insert(f->second.worktrees.begin(), f->second.worktrees.end());
		for (const std::string& p : locals)
			if (const auto it = cache_.dirs.find(p); it != cache_.dirs.end()) wts.insert(it->second.worktrees.begin(), it->second.worktrees.end());
		const auto fit = facts_.find(r.id);
		const std::vector<std::string> homes = anchors(local_roots(r.roots), fit != facts_.end() ? &fit->second : nullptr);
		for (const std::string& w : wts) {
			if (inside_any(homes, w) || std::any_of(homes.begin(), homes.end(), [&](const std::string& h) { return wslist::same_path(h, w); })) continue;
			if (const auto it = cache_.dirs.find(w); it != cache_.dirs.end()) items.push_back({ "Worktree " + base_name(w), it->second.bytes, true, w });
		}
		if (const auto f = facts_.find(r.id); f != facts_.end()) {
			if (f->second.transcripts) items.push_back({ "Engine transcripts", f->second.transcripts, true, "transcripts" });
			if (f->second.history) items.push_back({ "Session history", f->second.history, true, "history" });
			if (f->second.ledger) items.push_back({ "Change ledger", f->second.ledger, true, "ledger" });
		}
		std::stable_sort(items.begin(), items.end(), [](const SideItem& a, const SideItem& b) { return a.bytes > b.bytes; });
		for (const SideItem& i : items) {
			if (i.bytes == 0) continue;
			SizeTreemap::Tile t;
			t.key = i.key;
			t.label = i.label;
			t.bytes = i.bytes;
			t.color = color;
			t.muted = i.muted;
			tiles.push_back(std::move(t));
		}
		side_items_ = std::move(items);
		set_text(map_title_, r.name);
		set_text(map_hint_, r.sizing ? "Sizing\xE2\x80\xA6" : wssize::human(wsman::total(r)));
		set_text(side_title_, "ITS ITEMS");
		set_text(side_sub_, std::format("{} item{} \xC2\xB7 {}", side_items_.size(), side_items_.size() == 1 ? "" : "s", wssize::human(wsman::total(r))));
		map_->set_empty_text(r.sizing ? "Sizing\xE2\x80\xA6" : "Nothing in it");
		map_->set_selected({});
	}
	map_->set_tiles(std::move(tiles));

	// the side list: the first side_limit_ items, "Show More" for the rest
	std::vector<RichList::Row> rows;
	const size_t shown = std::min(side_items_.size(), side_limit_);
	for (size_t i = 0; i < shown; ++i) {
		const SideItem& item = side_items_[i];
		RichList::Row row;
		row.key = item.key;
		RichList::Seg name;
		name.text = item.label;
		name.fill = true;
		name.tone = item.muted ? RichList::Tone::Dim : RichList::Tone::Text;
		row.line1.push_back(name);
		RichList::Seg size;
		size.text = wssize::human(item.bytes);
		size.right = true;
		size.tone = RichList::Tone::Dim;
		size.size = -1.0f;
		row.line1.push_back(size);
		rows.push_back(std::move(row));
	}
	side_->set_rows(std::move(rows));
	set_visible(more_, side_items_.size() > shown);
	if (more_ != R_INVALID_ID && side_items_.size() > shown)
		Rbutton_set_text(more_, std::format("Show More ({} more)", side_items_.size() - shown).c_str());
}

void WorkspaceManager::fill_header() {
	set_text(stat_total_, stats_.scanned ? wssize::human(stats_.scanned) : "\xE2\x80\x94");
	set_text(stat_worktrees_, stats_.worktrees ? wssize::human(stats_.worktrees) : (facts_read_ && !job_ ? "None" : "\xE2\x80\x94"));
	set_text(stat_sessions_, stats_.sessions ? wssize::human(stats_.sessions) : "\xE2\x80\x94");
	set_text(stat_count_, std::to_string(stats_.workspaces));
	update_progress();
	if (refresh_ != R_INVALID_ID) Rbutton_set_text(refresh_, job_ ? "Restart" : "Refresh");
	const std::vector<std::string> picked = selection();
	if (count_ != R_INVALID_ID) {
		std::string text = rows_.size() == all_.size() ? std::format("{} workspace{}", all_.size(), all_.size() == 1 ? "" : "s")
		                                               : std::format("{} of {}", rows_.size(), all_.size());
		if (!checked_.empty()) text += std::format(" \xC2\xB7 {} selected", checked_.size());
		set_text(count_, text);
	}
	if (close_ != R_INVALID_ID)
		Rbutton_set_text(close_, picked.size() > 1 ? std::format("Close {} Workspaces\xE2\x80\xA6", picked.size()).c_str() : "Close Workspace\xE2\x80\xA6");
	if (open_ != R_INVALID_ID) Rwidget_set_enabled(open_, picked.size() == 1 ? R_TRUE : R_FALSE);
	if (close_ != R_INVALID_ID) Rwidget_set_enabled(close_, picked.empty() ? R_FALSE : R_TRUE);
	if (reveal_ != R_INVALID_ID) Rwidget_set_enabled(reveal_, picked.empty() ? R_FALSE : R_TRUE);
	if (map_ && zoom_.empty()) map_->set_selected(list_ && list_->selected_row() ? list_->selected_row()->key : std::string());
}

// ---------------------------------------------------------------------------
//  Selection and actions
// ---------------------------------------------------------------------------

void WorkspaceManager::zoom(const std::string& id) {
	zoom_ = id;
	side_limit_ = 12;
	if (!id.empty() && list_) list_->select_key(id);
	fill_map();
	fill_header();
	std::fprintf(stderr, "wsmanage: zoom %s\n", id.empty() ? "out" : id.c_str());
}

void WorkspaceManager::select_row(int index, unsigned modifiers) {
	if (!list_ || index < 0 || static_cast<size_t>(index) >= rows_.size()) return;
	const std::string id = rows_[static_cast<size_t>(index)].id;
#ifdef __APPLE__
	const bool toggle = (modifiers & R_MOD_SUPER) != 0;
#else
	const bool toggle = (modifiers & R_MOD_CTRL) != 0;
#endif
	if (modifiers & R_MOD_SHIFT) {
		// a range: from the anchor (else the row selected before) to this one
		int from = -1;
		for (size_t i = 0; i < rows_.size(); ++i)
			if (rows_[i].id == anchor_) from = static_cast<int>(i);
		if (from < 0) from = index;
		for (int i = std::min(from, index); i <= std::max(from, index); ++i) checked_.insert(rows_[static_cast<size_t>(i)].id);
	} else if (toggle) {
		const RichList::Row* before = list_->selected_row();
		if (checked_.empty() && before && before->key != id) checked_.insert(before->key); // Finder: the row selected joins
		if (!checked_.erase(id)) checked_.insert(id);
		anchor_ = id;
	} else {
		checked_.clear();
		anchor_ = id;
	}
	post_ui([this] {
		fill_table();
		fill_header();
	});
}

void WorkspaceManager::toggle_check(int index) {
	if (index < 0 || static_cast<size_t>(index) >= rows_.size()) return;
	const std::string& id = rows_[static_cast<size_t>(index)].id;
	if (!checked_.erase(id)) checked_.insert(id);
	anchor_ = id;
	fill_table();
	fill_header();
}

std::vector<std::string> WorkspaceManager::selection() const {
	std::vector<std::string> out;
	if (!checked_.empty()) {
		for (const wsman::Row& r : rows_)
			if (checked_.count(r.id)) out.push_back(r.id);
		return out;
	}
	if (list_)
		if (const RichList::Row* r = list_->selected_row()) out.push_back(r->key);
	return out;
}

void WorkspaceManager::open_selected() {
	const std::vector<std::string> picked = selection();
	if (picked.size() != 1 || !modal_ || !modal_->visible()) return;
	modal_->close();
	log::info("workspace manager: open " + picked.front());
	app_.workspaces().activate(picked.front());
}

void WorkspaceManager::reveal_selected() {
	const wslist::List& list = app_.workspaces().list();
	for (const std::string& id : selection()) {
		const wslist::Entry* e = list.find(id);
		if (!e || e->roots.empty() || !local_root(e->roots.front())) continue;
		const std::string path = e->roots.front();
		std::fprintf(stderr, "wsmanage: reveal %s\n", path.c_str());
		if (testing_) continue;
#ifdef __APPLE__
		std::vector<std::string> argv = { "open", "-R", path };
#elif defined(_WIN32)
		std::vector<std::string> argv = { "explorer", "/select," + fs::path(path).make_preferred().string() };
#else
		std::vector<std::string> argv = { "xdg-open", files::generic(fs::path(path).parent_path()) };
#endif
		run_async([argv] { Process::run(argv, {}); });
	}
}

void WorkspaceManager::close_selected(bool ask) {
	const std::vector<std::string> picked = selection();
	if (picked.empty()) return;
	const wslist::List& list = app_.workspaces().list();
	std::vector<std::string> names;
	int open_sessions = 0;
	for (const std::string& id : picked)
		if (const wslist::Entry* e = list.find(id)) {
			names.push_back(e->name);
			open_sessions += app_.sessions().activity_of(id).sessions;
		}
	if (names.empty()) return;
	if (ask) {
		std::string who = names.size() == 1 ? names.front() : std::format("{} workspaces", names.size());
		std::string text = std::format("Close {}? ", who);
		if (names.size() > 1) {
			std::string listed;
			for (size_t i = 0; i < names.size() && i < 8; ++i) listed += (i ? ", " : "") + names[i];
			if (names.size() > 8) listed += std::format(" and {} more", names.size() - 8);
			text += "(" + listed + ") ";
		}
		text += open_sessions > 0 ? std::format("Their {} open AI session{} stop. ", open_sessions, open_sessions == 1 ? "" : "s") : std::string();
		text += "Every session stays in the history, to resume later; the folders are not touched.";
		if (!confirm(app_.window(), names.size() == 1 ? "Close Workspace" : "Close Workspaces", text)) return;
	}
	for (const std::string& id : picked) {
		app_.workspaces().close(id, false);
		checked_.erase(id);
	}
	std::fprintf(stderr, "wsmanage: closed %zu workspace(s)\n", picked.size());
	if (modal_ && modal_->visible()) {
		rebuild();
		fill();
		if (list_->selected() < 0 && list_->size() > 0) list_->select(0);
	}
}

// ---------------------------------------------------------------------------
//  Tests
// ---------------------------------------------------------------------------

void WorkspaceManager::test(const std::string& what) {
	testing_ = true;
	if (what == "open" || what == "show") {
		show();
	} else if (what == "dump") {
		std::fprintf(stderr, "wsmanage: visible=%d rows=%zu of %zu selected=%d checked=%zu sort=%s zoom=%s scanning=%d\n",
			modal_ && modal_->visible() ? 1 : 0, rows_.size(), all_.size(), list_ ? list_->selected() : -1, checked_.size(),
			std::string(wsman::sort_key(sort_)).c_str(), zoom_.empty() ? "-" : zoom_.c_str(), job_ ? 1 : 0);
		std::fprintf(stderr, "wsmanage: stats scanned=%llu worktrees=%llu sessions=%llu workspaces=%zu\n",
			static_cast<unsigned long long>(stats_.scanned), static_cast<unsigned long long>(stats_.worktrees),
			static_cast<unsigned long long>(stats_.sessions), stats_.workspaces);
		const int64_t now = now_ms();
		for (size_t i = 0; i < rows_.size(); ++i) {
			const wsman::Row& r = rows_[i];
			std::fprintf(stderr,
				"wsmanage: row %zu \"%s\" branch=%s repo=\"%s\" active=\"%s\" sessions=%d open=%d changes=%d unreviewed=%d "
				"size=%llu folders=%llu worktrees=%llu(%d) history=%llu sized=%d state=%s%s\n",
				i, r.name.c_str(), r.branch.empty() ? "-" : r.branch.c_str(), wsman::repository_line(r).c_str(),
				r.active ? "This window" : wsman::ago(r.used, now).c_str(), r.sessions, r.open, r.changes, r.unreviewed,
				static_cast<unsigned long long>(wsman::total(r)), static_cast<unsigned long long>(r.folder_bytes),
				static_cast<unsigned long long>(r.worktree_bytes), r.worktrees, static_cast<unsigned long long>(r.session_bytes), r.sized ? 1 : 0,
				std::string(wsman::stage_label(wsman::stage_of(r))).c_str(), checked_.count(r.id) ? " (checked)" : "");
		}
		std::fprintf(stderr, "wsmanage: map tiles=%zu laid=%zu side=%zu of %zu\n", map_ ? map_->tiles().size() : 0, map_ ? map_->rects().size() : 0,
			side_ ? side_->size() : 0, side_items_.size());
		for (size_t i = 0; i < side_items_.size() && i < side_limit_; ++i)
			std::fprintf(stderr, "wsmanage: item %zu \"%s\" %llu\n", i, side_items_[i].label.c_str(), static_cast<unsigned long long>(side_items_[i].bytes));
	} else if (what.starts_with("select:")) {
		if (list_) list_->select(std::atoi(what.substr(7).c_str()), true); // as the arrows: the checked rows stay
	} else if (what.starts_with("check:")) {
		toggle_check(std::atoi(what.substr(6).c_str()));
	} else if (what.starts_with("sort:")) {
		if (const auto s = wsman::sort_of(what.substr(5))) {
			sort_ = *s;
			filling_ = true;
			const auto& all = wsman::sorts();
			if (sort_box_ != R_INVALID_ID) Rcombo_box_set_selected(sort_box_, static_cast<int>(std::find(all.begin(), all.end(), *s) - all.begin()));
			filling_ = false;
			rebuild();
			fill();
		}
	} else if (what.starts_with("filter:")) {
		if (filter_ != R_INVALID_ID) Rtext_input_set_text(filter_, what.substr(7).c_str());
		rebuild();
		fill();
	} else if (what.starts_with("zoom:")) {
		const std::string arg = what.substr(5);
		if (arg == "out") zoom({});
		else {
			const size_t n = static_cast<size_t>(std::atoi(arg.c_str()));
			if (n < rows_.size()) zoom(rows_[n].id);
		}
	} else if (what == "more") {
		side_limit_ += 20;
		fill_map();
	} else if (what == "refresh") {
		start_scan(true);
	} else if (what == "enter") {
		open_selected();
	} else if (what == "reveal") {
		reveal_selected();
	} else if (what == "close-selected") {
		close_selected(false);
	}
}

} // namespace ed
