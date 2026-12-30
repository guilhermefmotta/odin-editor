#include "workspace/workspace_changes.hpp"
#include "activity/activity_hub.hpp"

#include "app/editor_app.hpp"
#include "core/file_lock.hpp"
#include "core/files.hpp"
#include "core/log.hpp"
#include "core/modal_panel.hpp"
#include "core/process.hpp"
#include "core/toast.hpp"
#include "core/ui_kit.hpp"
#include "editor/document_manager.hpp"
#include "engine/engine.hpp"
#include "git/diff_view.hpp"
#include "git/git.hpp"
#include "git/repo_files.hpp"
#include "git/status_engine.hpp"
#include "session/agent_session.hpp"
#include "session/changes_tree.hpp"
#include "session/session_model.hpp"
#include "session/sessions.hpp"
#include "workspace/claims_center.hpp"
#include "workspace/folder_snapshot.hpp"
#include "workspace/search_scope.hpp"
#include "workspace/workspace.hpp"
#include "workspace/workspace_review.hpp"
#include "workspace/workspaces_panel.hpp"

#include <git2.h>
#include <zlib.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <format>
#include <limits>
#include <system_error>

namespace ed {

namespace {

int64_t now_ms() {
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

int64_t mtime_ms(const fs::path& path, uintmax_t* size = nullptr) {
	std::error_code error;
	const auto t = fs::last_write_time(path, error);
	if (error) return -1;
	if (size) {
		*size = fs::is_regular_file(path, error) ? fs::file_size(path, error) : 0;
		if (error) *size = 0;
	}
	// milliseconds since 1970: file_clock::to_sys is missing from MSVC, so the offset between the
	// clocks (whole seconds, measured once) keeps the same file time giving the same number
	using namespace std::chrono;
	static const seconds offset = round<seconds>(system_clock::now().time_since_epoch() - fs::file_time_type::clock::now().time_since_epoch());
	return duration_cast<milliseconds>(t.time_since_epoch() + offset).count();
}

std::string generic(const fs::path& p) { return wslist::normal(files::generic(p)); }

// a local path as the workspace's roots and git have it (/tmp is /private/tmp on macOS)
fs::path local_canonical(const fs::path& p) {
	if (p.empty() || files::is_remote(p)) return p;
	std::error_code error;
	const fs::path c = fs::weakly_canonical(p, error);
	return error ? p : c;
}

// a file's content when it is a regular file small enough to keep (nullopt: absent; `too_big`: there but not kept)
std::optional<std::string> read_small(const fs::path& path, bool* too_big = nullptr) {
	std::error_code error;
	if (too_big) *too_big = false;
	if (!fs::is_regular_file(path, error)) return std::nullopt;
	if (fs::file_size(path, error) > wsledger::kMaxBaseline) {
		if (too_big) *too_big = true;
		return std::string();
	}
	std::string text;
	if (!files::read(path, text)) return std::nullopt;
	return text;
}

bool path_exists(const fs::path& path) {
	std::error_code error;
	return fs::exists(path, error);
}

bool is_edit_tool(std::string_view name) {
	return name == "Edit" || name == "Write" || name == "MultiEdit" || name == "NotebookEdit" || name == "Delete" || name == "Move" ||
		name == "str_replace_based_edit_tool";
}

bool is_command_tool(std::string_view name) { return name == "Bash" || name == "BashOutput" || name == "PowerShell"; }

// a unified diff of two texts (libgit2, in process: no repository, no git program)
std::string unified(const std::optional<std::string>& before, const std::optional<std::string>& after, const std::string& shown, int* added, int* removed) {
	git_patch* patch = nullptr;
	git_diff_options opts = GIT_DIFF_OPTIONS_INIT;
	opts.context_lines = 3;
	const int rc = git_patch_from_buffers(&patch, before ? before->data() : nullptr, before ? before->size() : 0, before ? shown.c_str() : nullptr,
		after ? after->data() : nullptr, after ? after->size() : 0, after ? shown.c_str() : nullptr, &opts);
	if (rc != 0 || !patch) return {};
	size_t context = 0, add = 0, del = 0;
	git_patch_line_stats(&context, &add, &del, patch);
	if (added) *added = static_cast<int>(add);
	if (removed) *removed = static_cast<int>(del);
	std::string out;
	if (added == nullptr || removed == nullptr) {
		git_buf buf = GIT_BUF_INIT;
		if (git_patch_to_buf(&buf, patch) == 0 && buf.ptr) out.assign(buf.ptr, buf.size);
		git_buf_dispose(&buf);
	}
	git_patch_free(patch);
	return out;
}

int line_count(std::string_view text) {
	if (text.empty()) return 0;
	return static_cast<int>(std::count(text.begin(), text.end(), '\n')) + (text.back() == '\n' ? 0 : 1);
}

// the content git keeps at HEAD for a file of a repository (nullopt: not there, or no repository)
std::optional<std::string> head_content(const fs::path& file) {
	const auto repo = gitfiles::locate(file.parent_path());
	if (!repo) return std::nullopt;
	const std::string rel = files::relative_to(file, repo->root);
	if (rel.empty() || rel.starts_with("..")) return std::nullopt;
	const ProcessResult r = Process::run({ "git", "--no-optional-locks", "show", "HEAD:" + rel }, repo->root);
	if (!r.started || r.exit_code != 0) return std::nullopt;
	return r.out;
}

} // namespace

namespace wsfiles {

std::optional<std::string> read_small(const fs::path& path, bool* too_big) { return ed::read_small(path, too_big); }

int64_t mtime_ms(const fs::path& path, uintmax_t* size) { return ed::mtime_ms(path, size); }

std::string unified(const std::optional<std::string>& before, const std::optional<std::string>& after, const std::string& shown, int* added, int* removed) {
	git_patch* patch = nullptr;
	git_diff_options opts = GIT_DIFF_OPTIONS_INIT;
	opts.context_lines = 3;
	const int rc = git_patch_from_buffers(&patch, before ? before->data() : nullptr, before ? before->size() : 0, before ? shown.c_str() : nullptr,
		after ? after->data() : nullptr, after ? after->size() : 0, after ? shown.c_str() : nullptr, &opts);
	if (rc != 0 || !patch) return {};
	size_t context = 0, add = 0, del = 0;
	git_patch_line_stats(&context, &add, &del, patch);
	if (added) *added = static_cast<int>(add);
	if (removed) *removed = static_cast<int>(del);
	std::string out;
	git_buf buf = GIT_BUF_INIT;
	if (git_patch_to_buf(&buf, patch) == 0 && buf.ptr) out.assign(buf.ptr, buf.size);
	git_buf_dispose(&buf);
	git_patch_free(patch);
	return out;
}

} // namespace wsfiles

// ---------------------------------------------------------------------------
//  The store: <config>/workspace-changes/<id>.json, its baselines in <id>/<hash>.z
// ---------------------------------------------------------------------------

struct WorkspaceChanges::Store {
	fs::path dir = files::config_dir() / "workspace-changes";

	fs::path ledger_file(const std::string& id) const { return dir / (id + ".json"); }
	fs::path blob_file(const std::string& id, const std::string& hash) const { return dir / id / (hash + ".z"); }

	// the baseline kept (compressed: 8 bytes of its size, then zlib), once per content
	std::string put(const std::string& id, const std::string& content) {
		const std::string hash = wsledger::hash_text(content);
		const fs::path file = blob_file(id, hash);
		if (path_exists(file)) return hash;
		z_stream z{};
		if (deflateInit(&z, Z_DEFAULT_COMPRESSION) != Z_OK) return {};
		std::string out(8 + deflateBound(&z, static_cast<uLong>(content.size())), '\0');
		const uint64_t n = content.size();
		for (int i = 0; i < 8; ++i) out[static_cast<size_t>(i)] = static_cast<char>((n >> (8 * i)) & 0xff);
		z.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(content.data()));
		z.avail_in = static_cast<uInt>(content.size());
		z.next_out = reinterpret_cast<Bytef*>(out.data() + 8);
		z.avail_out = static_cast<uInt>(out.size() - 8);
		const int rc = deflate(&z, Z_FINISH);
		out.resize(8 + z.total_out);
		deflateEnd(&z);
		if (rc != Z_STREAM_END) return {};
		std::error_code error;
		fs::create_directories(file.parent_path(), error);
		if (!files::write(file, out)) return {};
		return hash;
	}

	std::optional<std::string> get(const std::string& id, const std::string& hash) const {
		std::string raw;
		if (hash.empty() || !files::read(blob_file(id, hash), raw) || raw.size() < 8) return std::nullopt;
		uint64_t n = 0;
		for (int i = 0; i < 8; ++i) n |= static_cast<uint64_t>(static_cast<unsigned char>(raw[static_cast<size_t>(i)])) << (8 * i);
		if (n > wsledger::kMaxBaseline) return std::nullopt;
		std::string out(n, '\0');
		z_stream z{};
		if (inflateInit(&z) != Z_OK) return std::nullopt;
		z.next_in = reinterpret_cast<Bytef*>(raw.data() + 8);
		z.avail_in = static_cast<uInt>(raw.size() - 8);
		z.next_out = reinterpret_cast<Bytef*>(out.data());
		z.avail_out = static_cast<uInt>(out.size());
		const int rc = inflate(&z, Z_FINISH);
		inflateEnd(&z);
		if (rc != Z_STREAM_END && !(rc == Z_BUF_ERROR && n == 0)) return std::nullopt;
		return out;
	}

	// the ledger on disk now (another window may have written it since)
	std::optional<wsledger::Ledger> read_ledger(const std::string& id) const {
		std::string text;
		if (id.empty() || !files::read(ledger_file(id), text)) return std::nullopt;
		return wsledger::parse(text);
	}

	// The baselines no entry refers to any more: neither `used` (this window's) nor the ledger on disk
	// (another window's), nor one written in the last minute (its ledger may not be on disk yet)
	void collect(const std::string& id, std::set<std::string> used) const {
		if (id.empty()) return;
		if (const auto on_disk = read_ledger(id)) {
			const std::set<std::string> theirs = wsledger::blobs(*on_disk);
			used.insert(theirs.begin(), theirs.end());
		}
		const int64_t young = now_ms() - 60 * 1000;
		std::error_code error;
		for (fs::directory_iterator it(dir / id, error), end; !error && it != end; it.increment(error)) {
			const fs::path p = it->path();
			if (p.extension() != ".z" || used.count(p.stem().string())) continue;
			if (mtime_ms(p) >= young) continue;
			std::error_code e;
			fs::remove(p, e);
		}
		std::error_code e;
		if (fs::is_empty(dir / id, e) && !e) fs::remove(dir / id, e);
	}

	// A baseline replaced (a tool call's result gave the content before it after all: wsledger::correct)
	// goes now, however young (collect keeps young ones: their ledger may not be on disk yet), unless an
	// entry of `used` or of the ledger on disk refers to it (a workspace opens in one window only)
	void drop(const std::string& id, const std::string& hash, std::set<std::string> used) const {
		if (id.empty() || hash.empty() || used.count(hash)) return;
		if (const auto on_disk = read_ledger(id); on_disk && wsledger::blobs(*on_disk).count(hash)) return;
		std::error_code e;
		fs::remove(blob_file(id, hash), e);
	}

	// bytes on disk (the report's storage overhead)
	uintmax_t bytes(const std::string& id) const {
		uintmax_t total = 0;
		std::error_code error;
		total += fs::file_size(ledger_file(id), error);
		if (error) total = 0;
		for (fs::directory_iterator it(dir / id, error), end; !error && it != end; it.increment(error)) {
			std::error_code e;
			total += fs::file_size(it->path(), e);
		}
		return total;
	}
};

// a shell command of a session at work: where it runs, what was changed before it
struct WorkspaceChanges::Command {
	std::string workspace, session;
	int64_t start = 0;
	std::vector<fs::path> folders;
	std::vector<gitstatus::RepoInfo> repos;
	std::set<std::string> before; // its repositories' changed files when it started (absolute)
	std::set<std::string> before_gone; // of them, those deleted already then (their absence is not the command's doing)
	std::string look_key;         // its folders outside git (wssnap::look_key)
	std::string line;             // its command line (wsledger::writer_of: the files it names)
	// what a worker read when it started: its folders outside git (wssnap: a look shared with the commands
	// starting within a moment of it), and the statuses of its repositories the window had none of (a
	// workspace in the background: not the window's)
	struct Start {
		std::atomic<bool> git_ready{ false };
		std::shared_ptr<wssnap::Look> look; // its own (taken by its worker) or another command's
		bool own_look = false;
		std::set<std::string> before, gone;
		long long ms = 0;
		bool ready() const { return git_ready.load(std::memory_order_acquire) && look && look->ready(); }
	};
	std::shared_ptr<Start> at_start = std::make_shared<Start>();
	// the look after it ended, begun when it ended (its worker takes it): the "before" of a command of
	// the same folders starting a moment later too (commands run one after another share it)
	std::shared_ptr<wssnap::Look> after;
	int waited = 0; // command_finished retries while the start's look is not done
};

namespace {
constexpr size_t kMaxSnapshotFiles = 50000; // a folder outside git bigger than this: what was seen is compared
constexpr int64_t kShareLookMs = 1500; // a look begun at most this long before a command starts is its "before" too
bool deleted_status(const gitmodel::StatusEntry& e) { return e.index == 'D' || e.worktree == 'D'; }
}

WorkspaceChanges::WorkspaceChanges(EditorApp& app) : Module(app), store_(std::make_unique<Store>()) {}
WorkspaceChanges::~WorkspaceChanges() { *alive_ = false; }

void WorkspaceChanges::init() {
	git_libgit2_init();
	std::weak_ptr<bool> alive = alive_;
	// every session's stream, whichever workspace it belongs to (shown or not)
	session::AgentSession::set_event_observer([this, alive](const session::AgentSession& s, const engine::Event& e) {
		if (const auto a = alive.lock(); a && *a) on_session_event(s, e);
	});
	auto& c = app_.commands();
	c.add("workspace.changes", "Workspace: Show Changes\xE2\x80\xA6 (what this workspace changed)", "", [this] { show(); });
	review_ = std::make_unique<WorkspaceReview>(app_, *this);
	review_->init();
	started_ = true;
	// another window's writes to the ledgers (a workspace sharing a folder, a revert there rebasing one
	// of this window's): a look at their times now and then (a stat each), and when the window comes back
	watch_timer_.start(2.0, true, [this] { reload_changed(); });
}

void WorkspaceChanges::shutdown() {
	*alive_ = false;
	session::AgentSession::set_event_observer({});
	save_timer_.cancel();
	notify_timer_.cancel();
	finish_timer_.cancel();
	watch_timer_.cancel();
	finishing_.clear();
	if (started_) save_now();
	started_ = false;
	tree_.reset();
	modal_.reset();
	review_.reset();
	git_libgit2_shutdown();
}

std::string WorkspaceChanges::active() const { return app_.workspaces().active_id(); }

const wsledger::Ledger& WorkspaceChanges::ledger(const std::string& id) {
	auto it = ledgers_.find(id);
	if (it == ledgers_.end()) {
		if (!id.empty()) disk_mtime_[id] = mtime_ms(store_->ledger_file(id));
		wsledger::Ledger l = store_->read_ledger(id).value_or(wsledger::Ledger{});
		saved_[id] = l;
		it = ledgers_.emplace(id, std::move(l)).first;
	}
	return it->second;
}

const wsledger::Ledger& WorkspaceChanges::fresh_ledger(const std::string& id) {
	ledger(id);
	if (id.empty()) return ledgers_[id];
	disk_mtime_[id] = mtime_ms(store_->ledger_file(id));
	const wsledger::Ledger disk = store_->read_ledger(id).value_or(wsledger::Ledger{});
	wsledger::Ledger& mine = ledgers_[id];
	wsledger::Ledger merged = wsledger::merge(saved_[id], mine, disk);
	saved_[id] = disk;
	if (!(merged == mine)) {
		mine = std::move(merged);
		notify_timer_.start(0.2, false, [this] {
			for (const auto& l : listeners_) l();
			app_.workspaces().rebuild_rows();
		});
	}
	return mine;
}

void WorkspaceChanges::reload_changed() {
	if (!started_) return;
	std::vector<std::string> moved;
	for (const auto& [id, l] : ledgers_) {
		if (id.empty() || dirty_.count(id)) continue; // this window writes it soon (merged then)
		const auto it = disk_mtime_.find(id);
		const int64_t now = mtime_ms(store_->ledger_file(id));
		if (it == disk_mtime_.end() || it->second != now) moved.push_back(id);
	}
	for (const std::string& id : moved) {
		std::fprintf(stderr, "[test] changes: %s's ledger changed on disk: read again\n", id.c_str());
		fresh_ledger(id);
	}
}

bool WorkspaceChanges::mine(const fs::path& path) const {
	const auto it = ledgers_.find(isolated_for_);
	return it != ledgers_.end() && wsledger::covers(it->second, generic(path));
}

wsledger::Split WorkspaceChanges::split(const fs::path& repo_root, const std::vector<gitmodel::StatusEntry>& entries) const {
	if (!isolating_) return { entries, {} };
	const auto it = ledgers_.find(isolated_for_);
	static const wsledger::Ledger empty;
	return wsledger::split(generic(repo_root), entries, it == ledgers_.end() ? empty : it->second);
}

std::string WorkspaceChanges::workspace_of_session(const std::string& key) const {
	if (!app_.workspaces().ready()) return {};
	const session::SessionRecord* r = app_.sessions().find_record(key);
	return r ? app_.workspaces().workspace_of(*r) : std::string();
}

bool WorkspaceChanges::isolating_for(const std::string& session_key) const {
	const std::string ws = workspace_of_session(session_key);
	return !ws.empty() && wsledger::shares_folder(app_.workspaces().list(), ws);
}

bool WorkspaceChanges::in_workspace_of(const std::string& session_key, const fs::path& path) const {
	const std::string ws = workspace_of_session(session_key);
	const auto it = ledgers_.find(ws);
	return it != ledgers_.end() && wsledger::covers(it->second, generic(path));
}

void WorkspaceChanges::workspaces_changed() {
	refresh_isolation();
	if (review_) review_->refresh();
}

void WorkspaceChanges::refresh_isolation() {
	if (!app_.workspaces().ready()) return;
	const std::string id = active();
	ledger(id); // loaded
	for (const wslist::Entry& e : app_.workspaces().list().items) ledger(e.id);
	const bool now = !id.empty() && wsledger::shares_folder(app_.workspaces().list(), id);
	if (now == isolating_ && id == isolated_for_) return;
	isolating_ = now;
	isolated_for_ = id;
	log::info(std::format("workspace changes: {} ({})", now ? "isolating" : "not isolating", id));
	for (const auto& l : listeners_) l();
}

// ---------------------------------------------------------------------------
//  Recording
// ---------------------------------------------------------------------------

std::string WorkspaceChanges::bot_of(const std::string& session) const {
	if (session.empty()) return {};
	const session::SessionRecord* rec = app_.sessions().find_record(session);
	return rec ? rec->agent : std::string();
}

// a worktree file's merge copy (<config>/worktrees/<run>.merge/, workspace/conflict_resolver): Odin's own,
// never a change of a workspace
static bool merge_copy(const fs::path& path) {
	static const std::string dir = files::generic(files::config_dir() / "worktrees") + "/";
	static const std::string real = [] {
		std::error_code ec;
		const fs::path r = fs::weakly_canonical(files::config_dir() / "worktrees", ec);
		return ec ? dir : files::generic(r) + "/";
	}();
	const std::string p = files::generic(path);
	for (const std::string* d : { &dir, &real })
		if (p.starts_with(*d) && p.find(".merge/", d->size()) != std::string::npos) return true;
	return false;
}

void WorkspaceChanges::record_now(const std::string& workspace, const fs::path& path, wsledger::Origin origin, const std::string& session,
	const std::string& tool, const std::string& bot) {
	if (workspace.empty() || path.empty() || files::is_remote(path) || merge_copy(path)) return;
	const std::string p = generic(path);
	ledger(workspace); // read from disk first
	wsledger::Ledger& l = ledgers_[workspace];
	if (l.find(p)) {
		wsledger::Change c;
		c.path = p;
		c.now = now_ms();
		// another session writing it too: one more writer of the entry (its baseline stays the first's)
		c.session = session;
		c.tool = tool;
		c.bot = bot.empty() ? bot_of(session) : bot;
		if (wsledger::record(l, c)) changed(workspace);
		return;
	}
	bool big = false;
	const std::optional<std::string> now = read_small(path, &big);
	if (big) {
		wsledger::Change c{ p, origin, wsledger::Base::None, {}, true, now_ms(), session, tool, bot.empty() ? bot_of(session) : bot };
		if (wsledger::record(l, c)) changed(workspace);
		return;
	}
	record_content(workspace, path, origin, now, session, tool, false, bot);
}

void WorkspaceChanges::record_content(const std::string& workspace, const fs::path& path, wsledger::Origin origin,
	const std::optional<std::string>& before, const std::string& session, const std::string& tool, bool correct, const std::string& bot) {
	if (workspace.empty() || path.empty() || files::is_remote(path) || merge_copy(path)) return;
	ledger(workspace);
	wsledger::Ledger& l = ledgers_[workspace];
	const std::string p = generic(path);
	wsledger::Base base = wsledger::Base::Absent;
	std::string blob;
	bool binary = false;
	if (before) {
		if (wsledger::keepable(*before)) {
			blob = store_->put(workspace, *before);
			base = blob.empty() ? wsledger::Base::None : wsledger::Base::Blob;
		} else {
			base = wsledger::Base::None;
			binary = true;
		}
	}
	bool any = false;
	if (correct) {
		const wsledger::Entry* e = l.find(p);
		const std::string old_blob = e && e->tool == tool && e->base == wsledger::Base::Blob ? e->blob : std::string();
		any = wsledger::correct(l, p, tool, base, blob, binary);
		// the baseline read when the call came is nobody's now: not left behind in the store
		if (any && !old_blob.empty() && old_blob != blob) {
			const std::set<std::string> used = wsledger::blobs(l);
			const fs::path dir = store_->dir;
			run_async([dir, workspace, old_blob, used] {
				Store s;
				s.dir = dir;
				s.drop(workspace, old_blob, used);
			});
		}
	}
	if (!any) {
		wsledger::Change c{ p, origin, base, blob, binary, now_ms(), session, correct ? std::string() : tool, bot.empty() ? bot_of(session) : bot };
		any = wsledger::record(l, c);
	}
	if (any) changed(workspace);
}

void WorkspaceChanges::changed(const std::string& workspace) {
	dirty_.insert(workspace);
	save_soon();
	app_.sessions().files_changed_in(scope::workspace_key(workspace)); // a bot's search of it reads its files again
	// the views follow, a burst of changes at a time
	notify_timer_.start(0.2, false, [this] {
		for (const auto& l : listeners_) l();
		app_.workspaces().rebuild_rows();
		if (modal_ && modal_->visible()) fill();
	});
}

void WorkspaceChanges::save_soon() {
	if (started_) save_timer_.start(1.0, false, [this] { save_now(); });
}

void WorkspaceChanges::save_now() {
	for (const std::string& id : dirty_) {
		const auto it = ledgers_.find(id);
		if (it == ledgers_.end() || id.empty()) continue;
		std::error_code error;
		fs::create_directories(store_->dir, error);
		// another window may have written it since it was read (a workspace shown there, a revert there
		// rebasing this one): read again and merged under its lock, so no window's entries are lost
		FileLock lock;
		const bool locked = lock.acquire_wait(store_->dir / (id + ".lock"), 500);
		const wsledger::Ledger disk = store_->read_ledger(id).value_or(wsledger::Ledger{});
		wsledger::Ledger merged = wsledger::merge(saved_[id], it->second, disk);
		if (merged.files.empty()) {
			fs::remove(store_->ledger_file(id), error);
		} else {
			files::write(store_->ledger_file(id), wsledger::to_json(merged).dump() + "\n");
		}
		disk_mtime_[id] = mtime_ms(store_->ledger_file(id)); // this window's own write: not "another window's"
		if (locked) lock.release();
		saved_[id] = merged;
		it->second = std::move(merged);
		if (it->second.files.empty()) {
			const fs::path dir = store_->dir;
			run_async([dir, id] {
				Store s;
				s.dir = dir;
				s.collect(id, {});
			});
		}
	}
	dirty_.clear();
}

void WorkspaceChanges::check_back(const std::string& workspace, std::vector<std::string> paths) {
	if (workspace.empty() || paths.empty()) return;
	const wsledger::Ledger& l = ledger(workspace);
	std::vector<wsledger::Entry> entries;
	for (const std::string& p : paths)
		if (const wsledger::Entry* e = l.find(p); e && e->base != wsledger::Base::None) entries.push_back(*e);
	if (entries.empty()) return;
	std::weak_ptr<bool> alive = alive_;
	run_async([this, alive, workspace, entries] {
		std::vector<std::pair<std::string, int64_t>> back;
		for (const wsledger::Entry& e : entries) {
			const std::optional<std::string> now = read_small(fs::path(e.path));
			if (wsledger::back_to_baseline(e, now.has_value(), now ? wsledger::hash_text(*now) : std::string())) back.emplace_back(e.path, e.last);
		}
		if (back.empty()) return;
		post_ui([this, alive, workspace, back] {
			if (const auto a = alive.lock(); !a || !*a) return;
			wsledger::Ledger& l = ledgers_[workspace];
			bool any = false;
			// an entry put back meanwhile (an undone revert: another time) stays
			for (const auto& [p, last] : back) {
				const wsledger::Entry* e = l.find(p);
				if (e && e->last == last) any |= wsledger::forget(l, p);
			}
			if (!any) return;
			const std::set<std::string> used = wsledger::blobs(l);
			const fs::path dir = store_->dir;
			run_async([dir, workspace, used] {
				Store s;
				s.dir = dir;
				s.collect(workspace, used);
			});
			changed(workspace);
		});
	});
}

// ---- the sessions' streams ----

fs::path WorkspaceChanges::tool_path(const session::AgentSession& s, const Json& input) const {
	std::string p = input["file_path"].as_string();
	if (p.empty()) p = input["notebook_path"].as_string();
	if (p.empty()) p = input["path"].as_string();
	if (p.empty()) return {};
	fs::path path(p);
	if (p.starts_with("~/")) path = files::home() / p.substr(2);
	if (path.is_relative()) path = s.run_cwd() / path;
	return local_canonical(path.lexically_normal());
}

// a tool call's key: the session's and the call's id (ACP engines number their calls per session: two
// sessions can both have a "call_1" at work)
// (`session`: AgentSession::writer_key, so each engine of a session is a writer of its own)
static std::string tool_key(const std::string& session, const std::string& id) { return session + '\n' + id; }

void WorkspaceChanges::on_session_event(const session::AgentSession& s, const engine::Event& e) {
	using Kind = engine::Event::Kind;
	if (e.kind == Kind::ToolStarted || e.kind == Kind::ToolFinished) {
		const std::string ws = workspace_of_session(s.key());
		if (ws.empty()) return;
		if (e.kind == Kind::ToolStarted) tool_started(s, ws, e.id, e.name, e.json);
		else {
			command_finished(tool_key(s.writer_key(), e.id));
			edit_finished(tool_key(s.writer_key(), e.id));
		}
		return;
	}
	if (e.kind != Kind::Line) return;
	const Json& line = e.json;
	const std::string& type = line["type"].as_string();
	if (type == "result") {
		commands_of_session_finished(s.writer_key());
		edits_of_session_finished(s.writer_key());
		return;
	}
	if (type != "assistant" && type != "user") return;
	const Json& content = line["message"]["content"];
	if (!content.is_array()) return;
	std::string ws;
	for (const Json& item : content.items()) {
		const std::string& kind = item["type"].as_string();
		if (kind != "tool_use" && kind != "tool_result") continue;
		if (ws.empty()) ws = workspace_of_session(s.key());
		if (ws.empty()) return;
		if (kind == "tool_use") tool_started(s, ws, item["id"].as_string(), item["name"].as_string(), item["input"]);
		else {
			const std::string id = item["tool_use_id"].as_string();
			tool_result(s, ws, id, line["toolUseResult"]);
			command_finished(tool_key(s.writer_key(), id));
			// whatever the result (done, failed, denied before it ran): the files it was about are
			// compared with their baselines again, so an edit that did not happen leaves no change behind
			edit_finished(tool_key(s.writer_key(), id));
		}
	}
}

void WorkspaceChanges::tool_started(const session::AgentSession& s, const std::string& workspace, const std::string& id, const std::string& name,
	const Json& input) {
	if (is_edit_tool(name)) {
		const fs::path path = tool_path(s, input);
		if (!path.empty()) {
			record_now(workspace, path, wsledger::Origin::Ai, s.writer_key(), id);
			// recorded before the user allowed it (a permission asked): its result checks it again
			if (!id.empty()) {
				PendingEdit& pending = edits_[tool_key(s.writer_key(), id)];
				pending.workspace = workspace;
				pending.session = s.writer_key();
				if (const std::string g = generic(path); std::find(pending.paths.begin(), pending.paths.end(), g) == pending.paths.end()) {
					pending.paths.push_back(g);
					// the file as this edit finds it (what its writer started from: an automatic merge's base for it)
					pending.before[g] = read_small(path);
				}
			}
		}
		// a move: where it goes is new
		if (name == "Move") {
			const std::string to = input["destination"].as_string().empty() ? input["new_path"].as_string() : input["destination"].as_string();
			if (!to.empty()) {
				fs::path t(to);
				if (t.is_relative()) t = s.run_cwd() / t;
				if (!path_exists(t)) record_content(workspace, t.lexically_normal(), wsledger::Origin::Ai, std::nullopt, s.writer_key(), id, false);
			}
		}
		return;
	}
	if (is_command_tool(name) && name != "BashOutput" && !id.empty() && !commands_.count(tool_key(s.writer_key(), id))) command_started(s, workspace, id, input["command"].as_string());
}

void WorkspaceChanges::tool_result(const session::AgentSession& s, const std::string& workspace, const std::string& id, const Json& result) {
	if (!result.is_object()) return;
	const std::string file = result["filePath"].as_string();
	if (file.empty()) return;
	fs::path path(file);
	if (path.is_relative()) path = s.run_cwd() / path;
	path = local_canonical(path.lexically_normal());
	// the content before the write, as the engine says (it corrects a baseline read after the write began)
	if (result["type"].as_string() == "create") record_content(workspace, path, wsledger::Origin::Ai, std::nullopt, s.writer_key(), id, true);
	else if (result["originalFile"].is_string()) record_content(workspace, path, wsledger::Origin::Ai, result["originalFile"].as_string(), s.writer_key(), id, true);
	// what the edit started from, as the engine says
	if (const auto pe = edits_.find(tool_key(s.writer_key(), id)); pe != edits_.end()) {
		if (result["type"].as_string() == "create") pe->second.before[generic(path)] = std::string();
		else if (result["originalFile"].is_string()) pe->second.before[generic(path)] = result["originalFile"].as_string();
	}
	else record_now(workspace, path, wsledger::Origin::Ai, s.writer_key(), {});
	check_back(workspace, { generic(path) });
}

void WorkspaceChanges::edit_finished(const std::string& id) {
	const auto it = edits_.find(id);
	if (it == edits_.end()) return;
	PendingEdit done = std::move(it->second);
	edits_.erase(it);
	// the writer's post-write snapshot (the Compare of two writers, workspace/conflict_sheet): kept
	// once a second session wrote the file, or for the first one in case another follows
	if (!done.workspace.empty() && !done.session.empty()) {
		wsledger::Ledger& l = ledgers_[done.workspace];
		bool any = false;
		for (const std::string& p : done.paths) {
			const wsledger::Entry* e = l.find(p);
			if (!e || !wsledger::written_by(*e, done.session)) continue;
			const std::optional<std::string> after = read_small(fs::path(p));
			if (!after || !wsledger::keepable(*after)) continue;
			const std::string blob = store_->put(done.workspace, *after);
			if (!blob.empty() && wsledger::set_after(l, p, done.session, blob)) any = true;
			if (const auto b = done.before.find(p); b != done.before.end() && b->second && wsledger::keepable(*b->second)) {
				const std::string before = store_->put(done.workspace, *b->second);
				if (!before.empty() && wsledger::set_before(l, p, done.session, before)) any = true;
			}
			// written while another session (this workspace's or another one's sharing the folder,
			// any window) was still editing it, its turn not over: the two writers are in conflict
			// (the Activity item, Compare Writers); not when the other one has written nothing yet
			for (const claims::Claim& other : app_.claims().others_on(p, done.session)) {
				const std::string other_ws = other.workspace == done.workspace ? std::string() : other.workspace;
				const wsledger::Entry* theirs = other_ws.empty() ? l.find(p) : fresh_ledger(other_ws).find(p);
				bool wrote = false;
				if (theirs)
					for (const wsledger::Writer& w : theirs->writers) wrote |= w.session == other.session && !w.after.empty();
				if (!wrote) continue;
				if (wsledger::mark_conflict(ledgers_[done.workspace], p, other.session, other_ws, now_ms())) {
					any = true;
					std::fprintf(stderr, "[test] changes: conflict on %s (%s / %s%s%s)\n", p.c_str(), done.session.c_str(), other.session.c_str(),
						other_ws.empty() ? "" : " of ", other_ws.c_str());
				}
				break;
			}
		}
		if (any) changed(done.workspace);
	}
	check_back(done.workspace, std::move(done.paths));
}

std::vector<WorkspaceChanges::Conflict> WorkspaceChanges::conflicts() {
	std::vector<Conflict> out;
	if (!app_.workspaces().ready()) return out;
	for (const wslist::Entry& w : app_.workspaces().list().items) {
		for (const wsledger::Entry& e : ledger(w.id).files) {
			if (!wsledger::open_conflict(e)) continue;
			Conflict c;
			c.workspace = w.id;
			c.path = e.path;
			c.with = e.conflict_with;
			c.with_workspace = e.conflict_workspace;
			c.since = e.conflict_at;
			if (const std::optional<wsledger::Writer> b = wsledger::latest_writer(e)) {
				c.session = b->session;
				c.bot = b->bot;
			}
			for (const wsledger::Writer& x : e.writers)
				if (x.session == c.with) c.with_bot = x.bot;
			out.push_back(std::move(c));
		}
	}
	return out;
}

void WorkspaceChanges::resolved(const std::string& workspace, const std::string& path, const std::string& summary) {
	if (workspace.empty()) return;
	ledger(workspace);
	if (wsledger::set_resolution(ledgers_[workspace], path, summary, now_ms())) changed(workspace);
}

std::string WorkspaceChanges::put_blob(const std::string& workspace, const std::string& content) {
	if (workspace.empty() || !wsledger::keepable(content)) return {};
	return store_->put(workspace, content);
}

bool WorkspaceChanges::write_file(const std::string& workspace, const std::string& path, const std::string& content) {
	if (workspace.empty() || path.empty()) return false;
	record_now(workspace, fs::path(path), wsledger::Origin::Editor, {}, {});
	if (!files::write(fs::path(path), content)) return false;
	// a change after the review: unreviewed again
	ledger(workspace);
	if (wsledger::clear_viewed(ledgers_[workspace], generic(fs::path(path)))) changed(workspace);
	check_back(workspace, { generic(fs::path(path)) });
	return true;
}

void WorkspaceChanges::set_merge(const std::string& workspace, const std::string& path, const wsledger::Merge& merge, const std::string& summary) {
	if (workspace.empty()) return;
	ledger(workspace);
	wsledger::Ledger& l = ledgers_[workspace];
	bool any = wsledger::set_merge(l, path, merge, summary, now_ms());
	any |= wsledger::clear_viewed(l, path);
	if (any) changed(workspace);
}

void WorkspaceChanges::undo_merge(const std::string& workspace, const std::string& path) {
	if (workspace.empty()) return;
	ledger(workspace);
	if (wsledger::undo_merge(ledgers_[workspace], path, now_ms())) changed(workspace);
}

void WorkspaceChanges::drop_writer(const std::string& workspace, const std::string& path, const std::string& session) {
	if (workspace.empty()) return;
	ledger(workspace);
	if (wsledger::drop_writer(ledgers_[workspace], path, session)) changed(workspace);
}

bool WorkspaceChanges::edit_in_flight(const std::string& path, const std::string& writer) const {
	const std::string p = generic(local_canonical(fs::path(path)));
	return std::any_of(edits_.begin(), edits_.end(), [&](const auto& e) {
		return e.second.session == writer && std::find(e.second.paths.begin(), e.second.paths.end(), p) != e.second.paths.end();
	});
}

void WorkspaceChanges::edits_of_session_finished(const std::string& session_key) {
	std::vector<std::string> ids;
	for (const auto& [id, e] : edits_)
		if (e.session == session_key) ids.push_back(id);
	for (const std::string& id : ids) edit_finished(id);
}

void WorkspaceChanges::command_started(const session::AgentSession& s, const std::string& workspace, const std::string& id, const std::string& line) {
	auto cmd = std::make_unique<Command>();
	cmd->line = line;
	cmd->workspace = workspace;
	cmd->session = s.writer_key();
	cmd->start = now_ms();
	cmd->folders.push_back(local_canonical(s.run_cwd()));
	for (const std::string& d : s.add_dirs()) cmd->folders.push_back(local_canonical(fs::path(d)));
	// its repositories: those the status engine knows in its folders, and the one holding its folder
	if (const auto engine = app_.git().engine()) {
		for (const gitstatus::RepoInfo& r : engine->repos()) {
			const std::string root = generic(r.root);
			for (const fs::path& f : cmd->folders) {
				const std::string folder = generic(f);
				if (wslist::path_in(folder, root) || wslist::path_in(root, folder)) {
					cmd->repos.push_back(r);
					break;
				}
			}
		}
	}
	// (canonical, as the status engine and the ledger have paths: /tmp is /private/tmp on macOS)
	if (auto own = gitfiles::locate(local_canonical(s.run_cwd()))) {
		own->root = local_canonical(own->root);
		const bool known = std::any_of(cmd->repos.begin(), cmd->repos.end(),
			[&](const gitstatus::RepoInfo& r) { return files::same_path(local_canonical(r.root), own->root); });
		if (!known) cmd->repos.push_back(*own);
	}
	// what was changed already (the statuses known now: no git run); a repository the window has no
	// status of (a workspace in the background, a folder not shown) is read by the worker below
	std::vector<gitstatus::RepoInfo> unknown;
	for (const gitstatus::RepoInfo& r : cmd->repos) {
		const gitstatus::SnapshotPtr snap = app_.git().repo_status(r.root);
		if (!snap || !snap->ok) {
			unknown.push_back(r);
			continue;
		}
		for (const gitmodel::StatusEntry& e : snap->status.entries) {
			const std::string p = generic(r.root / fs::path(e.path));
			cmd->before.insert(p);
			if (deleted_status(e)) cmd->before_gone.insert(p);
		}
	}
	// its folders outside its repositories, as they are now: its own folders, whichever workspace is shown.
	// A look of the same folders begun a moment ago (another command of a session running several at
	// once, the "after" of the command that just ended) is this one's too: no walk of its own
	std::vector<std::string> folders, repos;
	for (const fs::path& f : cmd->folders) folders.push_back(generic(f));
	for (const gitstatus::RepoInfo& r : cmd->repos) repos.push_back(generic(r.root));
	cmd->look_key = wssnap::look_key(folders, repos);
	const std::shared_ptr<Command::Start> at = cmd->at_start;
	at->look = looks_->find(cmd->look_key, std::max(cmd->start - kShareLookMs, looks_->last_end(cmd->look_key)), cmd->start);
	if (!at->look) {
		at->look = std::make_shared<wssnap::Look>(cmd->start);
		at->own_look = true;
		looks_->add(cmd->look_key, at->look, cmd->start);
	}
	std::fprintf(stderr, "[test] command of %s started at %lld (look %s)\n", workspace.c_str(), static_cast<long long>(cmd->start), at->own_look ? "own" : "shared");
	const auto engine = app_.git().engine();
	run_async([at, folders, repos, unknown, engine] {
		const auto t0 = std::chrono::steady_clock::now();
		if (at->own_look) at->look->set(wssnap::take(folders, repos, [](std::string_view name) { return Workspace::skipped_dir(name); }, kMaxSnapshotFiles));
		for (const gitstatus::RepoInfo& r : unknown) {
			const gitstatus::SnapshotPtr snap = engine ? engine->refresh_now(r, true) : nullptr;
			if (!snap || !snap->ok) continue;
			for (const gitmodel::StatusEntry& e : snap->status.entries) {
				const std::string p = generic(r.root / fs::path(e.path));
				at->before.insert(p);
				if (deleted_status(e)) at->gone.insert(p);
			}
		}
		at->ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
		at->git_ready.store(true, std::memory_order_release);
	});
	commands_[tool_key(s.writer_key(), id)] = std::move(cmd);
}

std::vector<wsledger::Span> WorkspaceChanges::spans_now() const {
	std::vector<wsledger::Span> out = finished_spans_;
	for (const auto& [id, c] : commands_) {
		out.push_back({ c->workspace, c->start, 0, {}, c->line });
		for (const fs::path& f : c->folders) out.back().folders.push_back(generic(f));
	}
	return out;
}

void WorkspaceChanges::commands_of_session_finished(const std::string& session_key) {
	std::vector<std::string> ids;
	for (const auto& [id, c] : commands_)
		if (c->session == session_key) ids.push_back(id);
	for (const std::string& id : ids) command_finished(id);
}

void WorkspaceChanges::command_finished(const std::string& id) {
	const auto it = commands_.find(id);
	if (it == commands_.end()) return;
	std::shared_ptr<Command> cmd(std::move(it->second));
	commands_.erase(it);
	const int64_t end = now_ms();
	looks_->ended(cmd->look_key, end); // a look begun before now misses what it did: no later command's "before"
	cmd->after = std::make_shared<wssnap::Look>(end);
	looks_->add(cmd->look_key, cmd->after, end);
	finish_command(std::move(cmd), end);
}

void WorkspaceChanges::finish_command(std::shared_ptr<Command> cmd, int64_t end) {
	// the look taken when it started is not done yet (a big folder): a moment later (a few seconds at most)
	if (!cmd->at_start->ready() && cmd->waited < 100) {
		++cmd->waited;
		finishing_.emplace_back(std::move(cmd), end);
		if (!finish_timer_.active())
			finish_timer_.start(0.1, false, [this] {
				auto waiting = std::move(finishing_);
				finishing_.clear();
				for (auto& [c, at] : waiting) finish_command(std::move(c), at);
			});
		return;
	}
	const bool looked = cmd->at_start->ready();
	if (cmd->at_start->git_ready.load(std::memory_order_acquire)) {
		cmd->before.insert(cmd->at_start->before.begin(), cmd->at_start->before.end());
		cmd->before_gone.insert(cmd->at_start->gone.begin(), cmd->at_start->gone.end());
	}
	// the span it ran (another workspace's command finishing later tells whose a file is: writer_of)
	finished_spans_.push_back({ cmd->workspace, cmd->start, end, {}, cmd->line });
	for (const fs::path& f : cmd->folders) finished_spans_.back().folders.push_back(generic(f));
	std::erase_if(finished_spans_, [&](const wsledger::Span& sp) { return end - sp.end > 10 * 60 * 1000; });
	std::vector<std::string> folders, repos;
	for (const fs::path& f : cmd->folders) folders.push_back(generic(f));
	for (const gitstatus::RepoInfo& r : cmd->repos) repos.push_back(generic(r.root));
	const auto engine = app_.git().engine();
	std::weak_ptr<bool> alive = alive_;
	run_async([this, alive, cmd, folders, repos, looked, engine, end] {
		struct Found {
			std::string path;
			wsledger::Base base = wsledger::Base::None;
			std::optional<std::string> content; // Base::Blob
			int64_t mtime = -1; // when it was written (-1: gone)
		};
		auto found = std::make_shared<std::vector<Found>>();
		const auto scan_started = std::chrono::steady_clock::now();
		const int64_t since = cmd->start - 1500; // a time's granularity, a clock's skew
		std::set<std::string> seen;
		auto moved = [&](const fs::path& p) {
			uintmax_t size = 0;
			const int64_t t = mtime_ms(p, &size);
			return t < 0 || t >= since;
		};
		for (const gitstatus::RepoInfo& r : cmd->repos) {
			gitstatus::SnapshotPtr snap = engine ? engine->refresh_now(r, true) : nullptr;
			if (!snap || !snap->ok) continue;
			for (const gitmodel::StatusEntry& e : snap->status.entries) {
				if (e.conflicted()) continue;
				std::vector<std::string> paths;
				const std::string abs = generic(r.root / fs::path(e.path));
				const bool dir = !e.path.empty() && e.path.back() == '/';
				if (dir) {
					// an untracked folder: its files (a few)
					std::error_code error;
					size_t n = 0;
					for (fs::recursive_directory_iterator it(r.root / fs::path(e.path), error), stop; !error && it != stop && n < 200; it.increment(error)) {
						if (it->is_regular_file(error)) {
							paths.push_back(generic(it->path()));
							++n;
						}
					}
				} else {
					paths.push_back(abs);
				}
				for (const std::string& p : paths) {
					const bool was = cmd->before.count(p) || (dir && cmd->before.count(abs));
					if (was && !moved(fs::path(p))) continue; // changed before the command, not by it
					// deleted before it started, and still: not the command's (no time moved: it is just gone)
					if (was && cmd->before_gone.count(p) && mtime_ms(fs::path(p)) < 0) continue;
					if (!seen.insert(p).second) continue;
					Found f;
					f.path = p;
					if (e.untracked()) f.base = was ? wsledger::Base::None : wsledger::Base::Absent;
					else if (e.index == 'A' && !was) f.base = wsledger::Base::Absent;
					else if (auto head = head_content(fs::path(p))) {
						f.base = wsledger::Base::Blob; // HEAD's (the content before it when it was clean)
						f.content = std::move(head);
					}
					f.mtime = mtime_ms(fs::path(p));
					found->push_back(std::move(f));
				}
			}
		}
		// its folders outside git: looked at again (the look begun when it ended: a command starting
		// next waits for it as its own "before") and compared with the look taken when it started
		size_t stat_count = 0;
		std::shared_ptr<wssnap::Look> after = cmd->after;
		if (!after) after = std::make_shared<wssnap::Look>(end);
		if (!after->ready()) after->set(wssnap::take(folders, repos, [](std::string_view name) { return Workspace::skipped_dir(name); }, kMaxSnapshotFiles));
		if (looked) {
			const wssnap::Snapshot& later = after->snapshot();
			stat_count = later.files.size();
			for (const wssnap::Found& c : wssnap::compare(cmd->at_start->look->snapshot(), later, cmd->start)) {
				if (!seen.insert(c.path).second) continue;
				// new: nothing before it; changed or deleted: no baseline outside git
				const auto stamp = later.files.find(c.path);
				found->push_back({ c.path, c.change == wssnap::Change::Added ? wsledger::Base::Absent : wsledger::Base::None, std::nullopt,
					stamp == later.files.end() ? -1 : stamp->second.mtime });
			}
		}
		const long long scan_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - scan_started).count();
		post_ui([this, alive, cmd, found, end, scan_ms, stat_count] {
			if (const auto a = alive.lock(); !a || !*a) return;
			std::vector<std::string> paths;
			for (const Found& f : *found) paths.push_back(f.path);
			// what another workspace's session changed meanwhile was that one's (since its look began: a
			// shared one may have begun a moment before the command)
			std::vector<const wsledger::Ledger*> others;
			for (const auto& [id, l] : ledgers_)
				if (id != cmd->workspace) others.push_back(&l);
			const int64_t from = std::min(cmd->start, cmd->at_start->look ? cmd->at_start->look->begun_ms() : cmd->start);
			std::vector<std::string> mine = wsledger::attribute(paths, from, end, others);
			// another workspace's command at work in the same folder then: the file is the one's that most
			// likely wrote it (the same answer when that one finishes: never both)
			const std::vector<wsledger::Span> spans = spans_now();
			size_t theirs = 0;
			std::erase_if(mine, [&](const std::string& p) {
				const auto f = std::find_if(found->begin(), found->end(), [&](const Found& x) { return x.path == p; });
				const std::string writer = wsledger::writer_of(p, f == found->end() ? -1 : f->mtime, spans);
				const bool other = !writer.empty() && writer != cmd->workspace;
				theirs += other ? 1 : 0;
				return other;
			});
			if (theirs > 0) std::fprintf(stderr, "[test] command of %s: %zu file(s) left to another workspace's command\n", cmd->workspace.c_str(), theirs);
			const std::set<std::string> keep(mine.begin(), mine.end());
			for (const Found& f : *found) {
				if (!keep.count(f.path)) continue;
				if (ledger(cmd->workspace).find(f.path)) {
					wsledger::Change c;
					c.path = f.path;
					c.now = now_ms();
					if (wsledger::record(ledgers_[cmd->workspace], c)) changed(cmd->workspace);
				} else if (f.base == wsledger::Base::Blob) {
					record_content(cmd->workspace, fs::path(f.path), wsledger::Origin::Command, f.content, cmd->session, {}, false);
				} else if (f.base == wsledger::Base::Absent) {
					record_content(cmd->workspace, fs::path(f.path), wsledger::Origin::Command, std::nullopt, cmd->session, {}, false);
				} else {
					wsledger::Change c{ f.path, wsledger::Origin::Command, wsledger::Base::None, {}, false, now_ms(), cmd->session, {} };
					if (wsledger::record(ledgers_[cmd->workspace], c)) changed(cmd->workspace);
				}
			}
			const wssnap::Snapshot* first = cmd->at_start->look && cmd->at_start->look->ready() ? &cmd->at_start->look->snapshot() : nullptr;
			std::fprintf(stderr, "[test] command of %s: %zu moved, %zu its own (ran %lld ms; checked %zu repos + %zu loose paths in %lld ms; first look %lld ms%s, %zu files%s)\n",
				cmd->workspace.c_str(), paths.size(), mine.size(), static_cast<long long>(end - cmd->start), cmd->repos.size(), stat_count, scan_ms,
				cmd->at_start->ms, cmd->at_start->own_look ? "" : ", shared", first ? first->files.size() : size_t{ 0 },
				first && !first->complete ? ", cut" : "");
			if (!mine.empty()) {
				log::info(std::format("workspace changes: a command changed {} file(s) for {}", mine.size(), cmd->workspace));
				check_back(cmd->workspace, mine);
			}
		});
	});
}

// ---- the editor ----

void WorkspaceChanges::editor_before(const fs::path& path) {
	if (!app_.workspaces().ready()) return;
	record_now(active(), path, wsledger::Origin::Editor, {}, {});
}

void WorkspaceChanges::editor_after(const fs::path& path) {
	if (!app_.workspaces().ready() || files::is_remote(path)) return;
	const std::string ws = active();
	if (!ledger(ws).find(generic(path))) record_now(ws, path, wsledger::Origin::Editor, {}, {});
	check_back(ws, { generic(path) });
}

void WorkspaceChanges::bot_before(const std::string& workspace, const fs::path& path, const std::string& session, const std::string& bot) {
	if (!app_.workspaces().ready()) return;
	record_now(workspace.empty() ? active() : workspace, path, session.empty() ? wsledger::Origin::Editor : wsledger::Origin::Ai, session, {}, bot);
}

void WorkspaceChanges::bot_after(const std::string& workspace, const fs::path& path, const std::string& session, const std::string& bot) {
	if (!app_.workspaces().ready() || files::is_remote(path)) return;
	const std::string ws = workspace.empty() ? active() : workspace;
	if (!ledger(ws).find(generic(path))) record_now(ws, path, session.empty() ? wsledger::Origin::Editor : wsledger::Origin::Ai, session, {}, bot);
	check_back(ws, { generic(path) });
}

void WorkspaceChanges::editor_created(const fs::path& path) {
	if (!app_.workspaces().ready()) return;
	record_content(active(), path, wsledger::Origin::Editor, std::nullopt, {}, {}, false);
}

void WorkspaceChanges::editor_removing(const fs::path& path) {
	if (!app_.workspaces().ready() || files::is_remote(path)) return;
	std::error_code error;
	if (!fs::is_directory(path, error)) {
		record_now(active(), path, wsledger::Origin::Editor, {}, {});
		return;
	}
	size_t n = 0;
	for (fs::recursive_directory_iterator it(path, error), end; !error && it != end && n < 500; it.increment(error)) {
		if (it->is_directory(error) && Workspace::skipped_dir(it->path().filename().string())) {
			it.disable_recursion_pending();
			continue;
		}
		if (it->is_regular_file(error)) {
			record_now(active(), it->path(), wsledger::Origin::Editor, {}, {});
			++n;
		}
	}
}

void WorkspaceChanges::editor_renamed(const fs::path& from, const fs::path& to) {
	if (!app_.workspaces().ready() || files::is_remote(to)) return;
	(void)from; // its files were recorded before (editor_removing): they are gone from there now
	std::error_code error;
	if (!fs::is_directory(to, error)) {
		if (!ledger(active()).find(generic(to))) record_content(active(), to, wsledger::Origin::Editor, std::nullopt, {}, {}, false);
		return;
	}
	size_t n = 0;
	for (fs::recursive_directory_iterator it(to, error), end; !error && it != end && n < 500; it.increment(error)) {
		if (it->is_regular_file(error)) {
			record_content(active(), it->path(), wsledger::Origin::Editor, std::nullopt, {}, {}, false);
			++n;
		}
	}
}

// ---- the user ----

void WorkspaceChanges::claim(const std::vector<fs::path>& paths) {
	const std::string ws = active();
	if (ws.empty() || paths.empty()) return;
	ledger(ws);
	std::weak_ptr<bool> alive = alive_;
	// the baselines from git HEAD (a worker: a git show each)
	run_async([this, alive, ws, paths] {
		auto bases = std::make_shared<std::vector<std::pair<fs::path, std::optional<std::string>>>>();
		for (const fs::path& p : paths) bases->emplace_back(p, head_content(p));
		post_ui([this, alive, ws, bases] {
			if (const auto a = alive.lock(); !a || !*a) return;
			for (auto& [p, head] : *bases) {
				if (ledger(ws).find(generic(p))) continue;
				if (head) record_content(ws, p, wsledger::Origin::Claimed, head, {}, {}, false);
				else if (gitfiles::locate(p.parent_path())) record_content(ws, p, wsledger::Origin::Claimed, std::nullopt, {}, {}, false); // new in the repository
				else {
					wsledger::Change c{ generic(p), wsledger::Origin::Claimed, wsledger::Base::None, {}, false, now_ms(), {}, {} };
					if (wsledger::record(ledgers_[ws], c)) changed(ws);
				}
			}
			app_.status("Added {} file{} to {}", bases->size(), bases->size() == 1 ? "" : "s", app_.workspaces().name());
		});
	});
}

void WorkspaceChanges::forget(const std::vector<fs::path>& paths) {
	const std::string ws = active();
	if (ws.empty()) return;
	ledger(ws);
	wsledger::Ledger& l = ledgers_[ws];
	bool any = false;
	for (const fs::path& p : paths) any |= wsledger::forget(l, generic(p));
	if (!any) return;
	const std::set<std::string> used = wsledger::blobs(l);
	const fs::path dir = store_->dir;
	run_async([dir, ws, used] {
		Store s;
		s.dir = dir;
		s.collect(ws, used);
	});
	changed(ws);
}

void WorkspaceChanges::set_viewed(const std::string& ws, const std::string& path, const std::string& stamp, bool on) {
	if (ws.empty()) return;
	ledger(ws);
	wsledger::Ledger& l = ledgers_[ws];
	const bool any = on ? wsledger::set_viewed(l, path, stamp, now_ms()) : wsledger::clear_viewed(l, path);
	if (any) changed(ws);
}

void WorkspaceChanges::mark_viewed(const std::vector<fs::path>& paths, bool on) {
	const std::string ws = active();
	if (ws.empty() || paths.empty()) return;
	if (!on) {
		for (const fs::path& p : paths) set_viewed(ws, generic(p), {}, false);
		return;
	}
	std::weak_ptr<bool> alive = alive_;
	run_async([this, alive, ws, paths] {
		auto stamps = std::make_shared<std::vector<std::pair<std::string, std::string>>>();
		for (const fs::path& p : paths) {
			bool big = false;
			const std::optional<std::string> now = read_small(p, &big);
			uintmax_t size = 0;
			const int64_t t = big ? mtime_ms(p, &size) : 0;
			stamps->emplace_back(generic(p), wsledger::stamp_of(now.has_value(), now && !big ? wsledger::hash_text(*now) : std::string(), t, size));
		}
		post_ui([this, alive, ws, stamps] {
			if (const auto a = alive.lock(); !a || !*a) return;
			for (const auto& [p, stamp] : *stamps) set_viewed(ws, p, stamp, true);
			app_.status("{} file{} marked reviewed", stamps->size(), stamps->size() == 1 ? "" : "s");
		});
	});
}

std::optional<std::string> WorkspaceChanges::baseline(const std::string& workspace, const std::string& hash) const { return store_->get(workspace, hash); }

void WorkspaceChanges::restore_entry(const std::string& ws, const wsledger::Entry& entry, const std::optional<std::string>& base) {
	if (ws.empty()) return;
	ledger(ws);
	wsledger::Entry e = entry;
	if (e.base == wsledger::Base::Blob) {
		if (!base) e.base = wsledger::Base::None;
		else e.blob = store_->put(ws, *base);
		if (e.blob.empty()) e.base = wsledger::Base::None;
	}
	if (wsledger::restore(ledgers_[ws], std::move(e))) changed(ws);
}

void WorkspaceChanges::forget_workspace(const std::string& ws) {
	if (ws.empty()) return;
	ledgers_.erase(ws);
	saved_.erase(ws);
	dirty_.erase(ws);
	waiting_.erase(ws);
	for (auto it = commands_.begin(); it != commands_.end();) it = it->second->workspace == ws ? commands_.erase(it) : std::next(it);
	for (auto it = edits_.begin(); it != edits_.end();) it = it->second.workspace == ws ? edits_.erase(it) : std::next(it);
	if (review_) review_->forget_workspace(ws);
	if (isolated_for_ == ws) isolated_for_.clear();
	// its baselines are its own folder's (content-addressed per workspace): no other ledger refers to them
	std::error_code error;
	fs::remove(store_->ledger_file(ws), error);
	fs::remove_all(store_->dir / ws, error);
	fs::remove(store_->dir / (ws + ".lock"), error);
	log::info(std::format("workspace changes: {} closed, its ledger and baselines removed", ws));
	for (const auto& l : listeners_) l();
}

void WorkspaceChanges::folder_left(const std::string& ws, const std::string& folder, const std::vector<std::string>& remaining) {
	if (ws.empty() || folder.empty()) return;
	ledger(ws);
	wsledger::Ledger& l = ledgers_[ws];
	const size_t n = wsledger::forget_under(l, folder, remaining);
	std::fprintf(stderr, "[test] workspace changes: %s left %s: %zu change(s) forgotten\n", ws.c_str(), folder.c_str(), n);
	if (n == 0) return;
	const std::set<std::string> used = wsledger::blobs(l);
	const fs::path dir = store_->dir;
	run_async([dir, ws, used] {
		Store s;
		s.dir = dir;
		s.collect(ws, used);
	});
	changed(ws);
}

std::vector<std::string> WorkspaceChanges::sharing(const std::string& ws) const {
	if (ws.empty() || !app_.workspaces().ready()) return {};
	return wsledger::sharing(app_.workspaces().list(), ws);
}

void WorkspaceChanges::rebase_baseline(const std::string& ws, const std::string& path, const std::string& content) {
	if (ws.empty()) return;
	ledger(ws);
	wsledger::Ledger& l = ledgers_[ws];
	wsledger::Entry* e = l.find(wslist::normal(path));
	if (!e || e->base != wsledger::Base::Blob) return;
	const std::string blob = store_->put(ws, content);
	if (blob.empty() || blob == e->blob) return;
	e->blob = blob;
	e->tool.clear(); // known now: no later tool result corrects it
	changed(ws);
	check_back(ws, { e->path });
}

// ---- sessions of a workspace not shown ----

bool WorkspaceChanges::defer(const std::string& session_key, const std::string& what, std::function<void()> action) {
	const std::string ws = workspace_of_session(session_key);
	if (ws.empty() || ws == active() || !app_.workspaces().list().find(ws)) {
		action();
		return false;
	}
	waiting_[ws].push_back({ what, std::move(action), session_key });
	publish_waiting();
	log::info(std::format("workspace changes: {} waits for {} ({})", what, ws, waiting_[ws].size()));
	std::fprintf(stderr, "[test] deferred to %s: %s\n", ws.c_str(), what.c_str());
	const wslist::Entry* e = app_.workspaces().list().find(ws);
	const std::string name = e ? e->name : std::string("another workspace");
	app_.workspaces().rebuild_rows();
	app_.toast().show(Toast::Kind::Info, std::format("{}: a session asks to {}", name, what), "Switch", [this, ws] { app_.workspaces().activate(ws); }, 8.0);
	return true;
}

void WorkspaceChanges::publish_waiting() {
	std::map<std::string, int> per_session;
	for (const auto& [ws, list] : waiting_)
		for (const Waiting& w : list)
			if (!w.session.empty()) ++per_session[w.session];
	app_.activity().set_asks("deferred", per_session);
}

bool WorkspaceChanges::in_background(const std::string& session_key) const {
	const std::string ws = workspace_of_session(session_key);
	return !ws.empty() && ws != active() && app_.workspaces().list().find(ws) != nullptr;
}

size_t WorkspaceChanges::waiting(const std::string& workspace) const {
	const auto it = waiting_.find(workspace);
	return it == waiting_.end() ? 0 : it->second.size();
}

void WorkspaceChanges::run_waiting(const std::string& workspace) {
	refresh_isolation();
	const auto it = waiting_.find(workspace);
	if (it == waiting_.end()) return;
	std::vector<Waiting> list = std::move(it->second);
	waiting_.erase(it);
	publish_waiting();
	for (Waiting& w : list) {
		std::fprintf(stderr, "[test] run waiting %s: %s\n", workspace.c_str(), w.what.c_str());
		if (w.action) w.action();
	}
	app_.workspaces().rebuild_rows();
}

// ---------------------------------------------------------------------------
//  The sheet: "Changes in Workspace 2"
// ---------------------------------------------------------------------------

bool WorkspaceChanges::build() {
	if (modal_) return root_ != R_INVALID_ID;
	const Rid find_bar = app_.widget("findwidget");
	const Rid overlay = find_bar != R_INVALID_ID ? Rwidget_get_parent(find_bar) : R_INVALID_ID;
	if (overlay == R_INVALID_ID) return false;
	modal_ = std::make_unique<ModalPanel>(overlay, files::generic(app_.ui_dir()), "Workspace changes", "files", "wschanges.content");
	modal_->set_size_policy("wschanges", 0.5f, 0.62f);
	root_ = Rwidget_create_from_xml_file(files::generic(app_.ui_dir() / "panels" / "workspace_changes.xml").c_str());
	if (root_ == R_INVALID_ID) return false;
	Rwidget_add_child(modal_->content(), root_);
	Rslot_set_fill(root_, 1.0f);
	const Rid tree = find_widget(root_, "wsch.tree");
	if (tree == R_INVALID_ID) return false;
	Rtree_view_set_multi_select(tree, R_TRUE);
	tree_ = std::make_unique<session::ChangesTree>(app_, tree);
	auto paths_of = [](const session::ChangesTree::Target& t, bool* other) {
		std::vector<fs::path> out;
		for (const auto* f : t.files) {
			out.emplace_back(f->id);
			if (other) *other = t.group == "other";
		}
		return out;
	};
	tree_->on_open = [this](const session::ChangesTree::Target& t) {
		if (!t.files.empty()) show_diff(t.files.front()->id, t.group == "other");
	};
	tree_->on_menu = [this, paths_of](const session::ChangesTree::Target& t, Rid menu) {
		static std::vector<fs::path> menu_paths;
		static bool menu_other = false;
		static WorkspaceChanges* self = nullptr;
		self = this;
		menu_paths = paths_of(t, &menu_other);
		const bool file = t.kind == session::ChangesTree::Target::Kind::File;
		auto add = [&](const char* text, RMenuItemClickedCallback cb, bool on = true) {
			const Rid item = Rmenu_add_item(menu, text);
			Rmenu_item_set_clicked_callback(item, cb, this);
			if (!on) Rwidget_set_enabled(item, R_FALSE);
		};
		add("Open Diff", [](Rid, void*) {
			if (!menu_paths.empty()) self->show_diff(files::generic(menu_paths.front()), menu_other);
		}, file);
		add("Open File", [](Rid, void*) {
			if (!menu_paths.empty() && path_exists(menu_paths.front())) {
				self->modal_->close();
				self->app_.docs().open(menu_paths.front());
			}
		}, file);
		Rmenu_add_separator(menu);
		if (t.group == "other") {
			add("Add to This Workspace", [](Rid, void*) { self->claim(menu_paths); });
		} else {
			// reviewed: kept in the ledger (its baseline, its diff), shown reviewed and out of the pending
			// count until it changes again; Forget: out of the workspace's changes altogether
			const bool all_viewed = !menu_paths.empty() && std::all_of(menu_paths.begin(), menu_paths.end(), [this](const fs::path& p) {
				return std::any_of(rows_.begin(), rows_.end(), [&](const Row& r) { return !r.other && r.viewed && files::same_path(fs::path(r.path), p); });
			});
			if (all_viewed) add("Mark Not Reviewed", [](Rid, void*) { self->mark_viewed(menu_paths, false); });
			else add("Mark Reviewed", [](Rid, void*) { self->mark_viewed(menu_paths, true); });
			add("Not This Workspace's (Forget)", [](Rid, void*) { self->forget(menu_paths); });
		}
	};
	if (const Rid b = find_widget(root_, "wsch.reviewed"); b != R_INVALID_ID) {
		Rbutton_set_clicked_callback(b, [](Rid, void* u) {
			auto* self = static_cast<WorkspaceChanges*>(u);
			std::vector<fs::path> all;
			for (const Row& r : self->rows_)
				if (!r.other && !r.viewed) all.emplace_back(r.path);
			self->mark_viewed(all, true); // kept (their diffs stay), out of the pending count
		}, this);
	}
	if (const Rid b = find_widget(root_, "wsch.done"); b != R_INVALID_ID)
		Rbutton_set_clicked_callback(b, [](Rid, void* u) { static_cast<WorkspaceChanges*>(u)->modal_->close(); }, this);
	return true;
}

void WorkspaceChanges::show() {
	if (!app_.workspaces().ready() || active().empty()) return app_.status("No workspace yet.");
	if (!build()) return;
	refresh_isolation();
	modal_->set_title("Changes \xC2\xB7 " + app_.workspaces().name());
	modal_->open();
	fill();
}

void WorkspaceChanges::fill() {
	if (!modal_ || !tree_) return;
	const std::string ws = active();
	const wsledger::Ledger l = ledger(ws);
	// the other changes: what git lists in the workspace's repositories that is not its own (only
	// when another workspace shares a folder: else everything there is this one's to see)
	std::vector<std::string> others;
	if (isolating_) {
		std::vector<std::string> roots;
		for (const WorkspaceRoot& r : app_.workspace().roots().list()) roots.push_back(generic(r.path));
		for (const auto& [key, snap] : app_.git().repo_statuses()) {
			if (!snap || !snap->ok) continue;
			const std::string root = generic(snap->repo.root);
			if (!std::any_of(roots.begin(), roots.end(), [&](const std::string& r) { return wslist::path_in(r, root) || wslist::path_in(root, r); })) continue;
			for (const gitmodel::StatusEntry& e : wsledger::split(root, snap->status.entries, l).others) {
				std::string p = root + "/" + e.path;
				while (p.size() > 1 && p.back() == '/') p.pop_back();
				others.push_back(std::move(p));
			}
		}
	}
	const int generation = ++fill_generation_;
	std::weak_ptr<bool> alive = alive_;
	const fs::path dir = store_->dir;
	std::vector<std::string> roots;
	for (const WorkspaceRoot& r : app_.workspace().roots().list()) roots.push_back(generic(r.path));
	run_async([this, alive, generation, ws, l, others, dir, roots] {
		Store s;
		s.dir = dir;
		auto rows = std::make_shared<std::vector<Row>>();
		for (const wsledger::Entry& e : l.files) {
			Row r;
			r.path = e.path;
			bool big = false;
			const std::optional<std::string> now = read_small(fs::path(e.path), &big);
			if (!e.viewed.empty()) {
				uintmax_t size = 0;
				const int64_t t = big ? mtime_ms(fs::path(e.path), &size) : 0;
				r.viewed = wsledger::is_viewed(e, wsledger::stamp_of(now.has_value(), now && !big ? wsledger::hash_text(*now) : std::string(), t, size));
			}
			if (e.base == wsledger::Base::Absent) {
				r.state = now ? 'A' : 'R';
				r.added = now ? line_count(*now) : 0;
			} else if (e.base == wsledger::Base::Blob) {
				const std::optional<std::string> before = s.get(ws, e.blob);
				if (!now) {
					r.state = 'D';
					r.removed = before ? line_count(*before) : 0;
				} else if (before) {
					r.state = 'M';
					unified(before, now, "f", &r.added, &r.removed);
				} else {
					r.state = '?';
				}
			} else {
				r.state = now ? '?' : 'D';
			}
			rows->push_back(std::move(r));
		}
		for (const std::string& p : others) {
			Row r;
			r.path = p;
			r.other = true;
			r.state = path_exists(fs::path(p)) ? 'M' : 'D';
			rows->push_back(std::move(r));
		}
		const uintmax_t bytes = s.bytes(ws);
		post_ui([this, alive, generation, rows, roots, bytes, ws] {
			if (const auto a = alive.lock(); !a || !*a) return;
			if (generation != fill_generation_ || !tree_) return;
			rows_ = std::move(*rows);
			std::vector<session::ChangesTree::Group> groups;
			std::vector<session::ChangesTree::File> files;
			std::map<std::string, size_t> group_of; // the folder a file is under -> its group
			size_t mine = 0, other = 0, reviewed = 0;
			for (const Row& r : rows_) {
				std::string group = "other", rel = r.path;
				if (!r.other) {
					++mine;
					reviewed += r.viewed ? 1 : 0;
					std::string root;
					for (const std::string& ro : roots)
						if (wslist::path_in(ro, r.path) && ro.size() > root.size()) root = ro;
					group = root.empty() ? "/" : root;
					if (!root.empty()) rel = r.path.substr(root.size() + (root.back() == '/' ? 0 : 1));
					if (!group_of.count(group)) {
						group_of[group] = groups.size();
						groups.push_back({ group, root.empty() ? std::string("Outside the workspace's folders") : fs::path(root).filename().string(),
							root.empty() ? std::string() : root, static_cast<int>(groups.size()) });
					}
				} else {
					++other;
					std::string root;
					for (const std::string& ro : roots)
						if (wslist::path_in(ro, r.path) && ro.size() > root.size()) root = ro;
					if (!root.empty()) rel = fs::path(root).filename().string() + "/" + r.path.substr(root.size() + (root.back() == '/' ? 0 : 1));
				}
				session::ChangesTree::File f;
				f.group = group;
				f.rel = rel.starts_with('/') ? rel.substr(1) : rel;
				f.id = r.path;
				f.added = r.added;
				f.removed = r.removed;
				f.state = r.state == 'R' ? 'M' : r.state;
				f.reviewed = r.viewed;
				if (r.state == '?') f.hint = "no baseline";
				files.push_back(std::move(f));
			}
			if (other > 0) {
				session::ChangesTree::Group g{ "other", std::format("Other changes ({})", other), "other workspaces or outside Odin", static_cast<int>(groups.size()) };
				g.folded = true;
				groups.push_back(std::move(g));
			}
			tree_->set(std::move(groups), std::move(files));
			const wslist::Entry* e = app_.workspaces().list().find(ws);
			std::string summary = mine == 0 ? std::string("No change made by this workspace yet.")
											 : std::format("{} file{} changed by {}", mine, mine == 1 ? "" : "s", e ? e->name : std::string("this workspace"));
			if (reviewed > 0) summary += std::format(" ({} reviewed)", reviewed);
			if (bytes > 0) summary += std::format(" \xC2\xB7 baselines {} KB", (bytes + 1023) / 1024);
			if (isolating_) summary += " \xC2\xB7 other workspaces share its folders: their changes are not counted here";
			set_text(find_widget(root_, "wsch.summary"), summary);
			const size_t pending = mine - reviewed;
			Rwidget_set_enabled(find_widget(root_, "wsch.reviewed"), pending > 0 ? R_TRUE : R_FALSE);
			modal_->set_badge(pending > 0 ? std::to_string(pending) : std::string());
		});
	});
}

void WorkspaceChanges::show_diff(const std::string& path, bool other) {
	const std::string ws = active();
	const wsledger::Ledger& l = ledger(ws);
	const wsledger::Entry* found = l.find(generic(fs::path(path)));
	const std::optional<wsledger::Entry> e = found && !other ? std::optional<wsledger::Entry>(*found) : std::nullopt;
	std::string shown = path;
	for (const WorkspaceRoot& r : app_.workspace().roots().list()) {
		const std::string root = generic(r.path);
		if (wslist::path_in(root, path) && path.size() > root.size()) shown = path.substr(root.size() + (root.back() == '/' ? 0 : 1));
	}
	const fs::path dir = store_->dir;
	std::weak_ptr<bool> alive = alive_;
	run_async([this, alive, ws, path, shown, e, dir] {
		Store s;
		s.dir = dir;
		std::optional<std::string> before, now = read_small(fs::path(path));
		std::string note;
		if (!e) {
			before = head_content(fs::path(path)); // another workspace's / outside Odin: against git HEAD
			note = "vs git HEAD";
		} else if (e->base == wsledger::Base::Blob) {
			before = s.get(ws, e->blob);
			note = "vs before this workspace changed it";
		} else if (e->base == wsledger::Base::Absent) {
			note = "a new file";
		} else {
			note = e->binary ? "too big or binary: no baseline was kept" : "changed by a command outside git: no baseline was kept";
		}
		std::string text = (e && e->base == wsledger::Base::None) ? std::string() : unified(before, now, shown, nullptr, nullptr);
		if (text.empty() && now && (!e || e->base == wsledger::Base::None)) text = untracked_diff_text(shown, *now);
		post_ui([this, alive, path, shown, text, note] {
			if (const auto a = alive.lock(); !a || !*a) return;
			if (text.empty()) return app_.status("{}: no difference with its baseline", shown);
			if (modal_) modal_->close();
			app_.git().diffs().show("wschanges:" + path, fs::path(shown).filename().string() + " (" + note + ")", text, fs::path(path).parent_path());
			app_.status("{}: {}", shown, note);
		});
	});
}

// ---- tests ----

void WorkspaceChanges::test(const std::string& what) {
	if (what == "dump") {
		refresh_isolation();
		std::fprintf(stderr, "changes: active=%s isolating=%d\n", active().c_str(), isolating_ ? 1 : 0);
		for (const wslist::Entry& w : app_.workspaces().list().items) {
			const wsledger::Ledger& l = ledger(w.id);
			std::fprintf(stderr, "changes: ws \"%s\" %zu file(s) waiting=%zu bytes=%llu\n", w.name.c_str(), l.files.size(), waiting(w.id),
				static_cast<unsigned long long>(store_->bytes(w.id)));
			for (const wsledger::Entry& e : l.files)
				std::fprintf(stderr, "changes:   %s %s base=%s%s%s session=%s bot=%s\n", std::string(wsledger::origin_name(e.origin)).c_str(), e.path.c_str(),
					e.base == wsledger::Base::Blob ? "blob" : e.base == wsledger::Base::Absent ? "absent" : "none", e.binary ? " binary" : "",
					e.viewed.empty() ? "" : " viewed", e.session.c_str(), e.writers.empty() ? "" : e.writers.front().bot.c_str());
		}
		for (const Row& r : rows_)
			std::fprintf(stderr, "changes: sheet %s%c %s +%d -%d%s\n", r.other ? "other " : "", r.state, r.path.c_str(), r.added, r.removed, r.viewed ? " reviewed" : "");
	} else if (what == "reload") { // as when the window comes back
		reload_changed();
	} else if (what == "show") {
		show();
	} else if (what.starts_with("forget:")) {
		forget({ fs::path(what.substr(7)) });
	} else if (what.starts_with("reviewed:")) { // the sheet's "Mark Reviewed" on a file
		mark_viewed({ fs::path(what.substr(9)) }, true);
	} else if (what.starts_with("unreviewed:")) {
		mark_viewed({ fs::path(what.substr(11)) }, false);
	} else if (what.starts_with("claim:")) {
		claim({ fs::path(what.substr(6)) });
	} else if (what.starts_with("diff:")) {
		const size_t n = static_cast<size_t>(std::atoi(what.substr(5).c_str()));
		if (n < rows_.size()) show_diff(rows_[n].path, rows_[n].other);
	} else if (what.starts_with("commit:")) { // Git Studio's Commit with this message (the focused repository)
		app_.git().commit(what.substr(7));
	} else if (what == "stage-all") {
		app_.git().stage_all();
	} else if (what == "expand") {
		if (tree_) tree_->expand_all();
	}
}

} // namespace ed
