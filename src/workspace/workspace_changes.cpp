#include "workspace/workspace_changes.hpp"

#include "app/editor_app.hpp"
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
#include "workspace/workspace.hpp"
#include "workspace/workspace_review.hpp"
#include "workspace/workspaces_panel.hpp"

#include <git2.h>
#include <zlib.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <format>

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

	// the baselines no entry refers to any more
	void collect(const std::string& id, const std::set<std::string>& used) const {
		std::error_code error;
		for (fs::directory_iterator it(dir / id, error), end; !error && it != end; it.increment(error)) {
			const fs::path p = it->path();
			if (p.extension() == ".z" && !used.count(p.stem().string())) fs::remove(p, error);
		}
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
};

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
}

void WorkspaceChanges::shutdown() {
	*alive_ = false;
	session::AgentSession::set_event_observer({});
	save_timer_.cancel();
	notify_timer_.cancel();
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
		wsledger::Ledger l;
		std::string text;
		if (!id.empty() && files::read(store_->ledger_file(id), text)) {
			if (auto read = wsledger::parse(text)) l = std::move(*read);
		}
		it = ledgers_.emplace(id, std::move(l)).first;
	}
	return it->second;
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

void WorkspaceChanges::record_now(const std::string& workspace, const fs::path& path, wsledger::Origin origin, const std::string& session,
	const std::string& tool) {
	if (workspace.empty() || path.empty() || files::is_remote(path)) return;
	const std::string p = generic(path);
	ledger(workspace); // read from disk first
	wsledger::Ledger& l = ledgers_[workspace];
	if (l.find(p)) {
		wsledger::Change c;
		c.path = p;
		c.now = now_ms();
		if (wsledger::record(l, c)) changed(workspace);
		return;
	}
	bool big = false;
	const std::optional<std::string> now = read_small(path, &big);
	if (big) {
		wsledger::Change c{ p, origin, wsledger::Base::None, {}, true, now_ms(), session, tool };
		if (wsledger::record(l, c)) changed(workspace);
		return;
	}
	record_content(workspace, path, origin, now, session, tool, false);
}

void WorkspaceChanges::record_content(const std::string& workspace, const fs::path& path, wsledger::Origin origin,
	const std::optional<std::string>& before, const std::string& session, const std::string& tool, bool correct) {
	if (workspace.empty() || path.empty() || files::is_remote(path)) return;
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
	if (correct) any = wsledger::correct(l, p, tool, base, blob, binary);
	if (!any) {
		wsledger::Change c{ p, origin, base, blob, binary, now_ms(), session, correct ? std::string() : tool };
		any = wsledger::record(l, c);
	}
	if (any) changed(workspace);
}

void WorkspaceChanges::changed(const std::string& workspace) {
	dirty_.insert(workspace);
	save_soon();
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
		if (it->second.files.empty()) {
			fs::remove(store_->ledger_file(id), error);
			fs::remove_all(store_->dir / id, error);
		} else {
			files::write(store_->ledger_file(id), wsledger::to_json(it->second).dump() + "\n");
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
	if (path.is_relative()) path = s.cwd() / path;
	return local_canonical(path.lexically_normal());
}

void WorkspaceChanges::on_session_event(const session::AgentSession& s, const engine::Event& e) {
	using Kind = engine::Event::Kind;
	if (e.kind == Kind::ToolStarted || e.kind == Kind::ToolFinished) {
		const std::string ws = workspace_of_session(s.key());
		if (ws.empty()) return;
		if (e.kind == Kind::ToolStarted) tool_started(s, ws, e.id, e.name, e.json);
		else command_finished(e.id);
		return;
	}
	if (e.kind != Kind::Line) return;
	const Json& line = e.json;
	const std::string& type = line["type"].as_string();
	if (type == "result") {
		commands_of_session_finished(s.key());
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
			command_finished(id);
		}
	}
}

void WorkspaceChanges::tool_started(const session::AgentSession& s, const std::string& workspace, const std::string& id, const std::string& name,
	const Json& input) {
	if (is_edit_tool(name)) {
		const fs::path path = tool_path(s, input);
		if (!path.empty()) record_now(workspace, path, wsledger::Origin::Ai, s.key(), id);
		// a move: where it goes is new
		if (name == "Move") {
			const std::string to = input["destination"].as_string().empty() ? input["new_path"].as_string() : input["destination"].as_string();
			if (!to.empty()) {
				fs::path t(to);
				if (t.is_relative()) t = s.cwd() / t;
				if (!path_exists(t)) record_content(workspace, t.lexically_normal(), wsledger::Origin::Ai, std::nullopt, s.key(), id, false);
			}
		}
		return;
	}
	if (is_command_tool(name) && name != "BashOutput" && !id.empty() && !commands_.count(id)) command_started(s, workspace, id);
}

void WorkspaceChanges::tool_result(const session::AgentSession& s, const std::string& workspace, const std::string& id, const Json& result) {
	if (!result.is_object()) return;
	const std::string file = result["filePath"].as_string();
	if (file.empty()) return;
	fs::path path(file);
	if (path.is_relative()) path = s.cwd() / path;
	path = local_canonical(path.lexically_normal());
	// the content before the write, as the engine says (it corrects a baseline read after the write began)
	if (result["type"].as_string() == "create") record_content(workspace, path, wsledger::Origin::Ai, std::nullopt, s.key(), id, true);
	else if (result["originalFile"].is_string()) record_content(workspace, path, wsledger::Origin::Ai, result["originalFile"].as_string(), s.key(), id, true);
	else record_now(workspace, path, wsledger::Origin::Ai, s.key(), {});
	check_back(workspace, { generic(path) });
}

void WorkspaceChanges::command_started(const session::AgentSession& s, const std::string& workspace, const std::string& id) {
	auto cmd = std::make_unique<Command>();
	cmd->workspace = workspace;
	cmd->session = s.key();
	cmd->start = now_ms();
	cmd->folders.push_back(local_canonical(s.cwd()));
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
	if (const auto own = gitfiles::locate(s.cwd())) {
		const bool known = std::any_of(cmd->repos.begin(), cmd->repos.end(), [&](const gitstatus::RepoInfo& r) { return files::same_path(r.root, own->root); });
		if (!known) cmd->repos.push_back(*own);
	}
	// what was changed already (the statuses known now: no git run)
	for (const gitstatus::RepoInfo& r : cmd->repos) {
		const gitstatus::SnapshotPtr snap = app_.git().repo_status(r.root);
		if (!snap || !snap->ok) continue;
		for (const gitmodel::StatusEntry& e : snap->status.entries) cmd->before.insert(generic(r.root / fs::path(e.path)));
	}
	commands_[id] = std::move(cmd);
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
	// the index's files under its folders outside its repositories (the folders that are no
	// repository: notes/, docs/ of ~/dev); its repositories come from git
	std::vector<std::string> loose;
	std::vector<std::string> loose_dirs;
	{
		const Workspace& ws = app_.workspace();
		std::vector<std::string> folders, repos;
		for (const fs::path& f : cmd->folders) folders.push_back(generic(f));
		for (const gitstatus::RepoInfo& r : cmd->repos) repos.push_back(generic(r.root));
		constexpr size_t kMaxLoose = 20000;
		for (const IndexEntry& e : ws.entries()) {
			if (loose.size() >= kMaxLoose) break;
			const std::string abs = e.root < 0 ? e.path : generic(ws.absolute(e.path));
			const bool in = std::any_of(folders.begin(), folders.end(), [&](const std::string& f) { return wslist::path_in(f, abs); });
			if (!in || std::any_of(repos.begin(), repos.end(), [&](const std::string& r) { return wslist::path_in(r, abs); })) continue;
			(e.is_dir ? loose_dirs : loose).push_back(abs);
		}
	}
	const auto engine = app_.git().engine();
	const int64_t end = now_ms();
	std::weak_ptr<bool> alive = alive_;
	run_async([this, alive, cmd, loose = std::move(loose), loose_dirs = std::move(loose_dirs), engine, end] {
		struct Found {
			std::string path;
			wsledger::Base base = wsledger::Base::None;
			std::optional<std::string> content; // Base::Blob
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
					if (!seen.insert(p).second) continue;
					Found f;
					f.path = p;
					if (e.untracked()) f.base = was ? wsledger::Base::None : wsledger::Base::Absent;
					else if (e.index == 'A' && !was) f.base = wsledger::Base::Absent;
					else if (auto head = head_content(fs::path(p))) {
						f.base = wsledger::Base::Blob; // HEAD's (the content before it when it was clean)
						f.content = std::move(head);
					}
					found->push_back(std::move(f));
				}
			}
		}
		for (const std::string& p : loose) {
			const int64_t t = mtime_ms(fs::path(p));
			if (t >= 0 && t < since) continue;
			if (!seen.insert(p).second) continue;
			found->push_back({ p, wsledger::Base::None, std::nullopt }); // deleted or changed: no baseline outside git
		}
		// new files in the folders outside git that moved (one level of each)
		std::set<std::string> known(loose.begin(), loose.end());
		known.insert(loose_dirs.begin(), loose_dirs.end());
		for (const std::string& d : loose_dirs) {
			const int64_t t = mtime_ms(fs::path(d));
			if (t < since) continue;
			std::error_code error;
			for (fs::directory_iterator it(fs::path(d), error), stop; !error && it != stop; it.increment(error)) {
				const std::string p = generic(it->path());
				if (known.count(p) || !it->is_regular_file(error) || !seen.insert(p).second) continue;
				found->push_back({ p, wsledger::Base::Absent, std::nullopt });
			}
		}
		const long long scan_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - scan_started).count();
		const size_t stat_count = loose.size() + loose_dirs.size();
		post_ui([this, alive, cmd, found, end, scan_ms, stat_count] {
			if (const auto a = alive.lock(); !a || !*a) return;
			std::vector<std::string> paths;
			for (const Found& f : *found) paths.push_back(f.path);
			// what another workspace's session changed meanwhile was that one's
			std::vector<const wsledger::Ledger*> others;
			for (const auto& [id, l] : ledgers_)
				if (id != cmd->workspace) others.push_back(&l);
			const std::vector<std::string> mine = wsledger::attribute(paths, cmd->start, end, others);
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
			std::fprintf(stderr, "[test] command of %s: %zu moved, %zu its own (ran %lld ms; checked %zu repos + %zu loose paths in %lld ms)\n",
				cmd->workspace.c_str(), paths.size(), mine.size(), static_cast<long long>(end - cmd->start), cmd->repos.size(), stat_count, scan_ms);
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

// ---- sessions of a workspace not shown ----

bool WorkspaceChanges::defer(const std::string& session_key, const std::string& what, std::function<void()> action) {
	const std::string ws = workspace_of_session(session_key);
	if (ws.empty() || ws == active() || !app_.workspaces().list().find(ws)) {
		action();
		return false;
	}
	waiting_[ws].push_back({ what, std::move(action) });
	log::info(std::format("workspace changes: {} waits for {} ({})", what, ws, waiting_[ws].size()));
	std::fprintf(stderr, "[test] deferred to %s: %s\n", ws.c_str(), what.c_str());
	const wslist::Entry* e = app_.workspaces().list().find(ws);
	const std::string name = e ? e->name : std::string("another workspace");
	app_.workspaces().rebuild_rows();
	app_.toast().show(Toast::Kind::Info, std::format("{}: a session asks to {}", name, what), "Switch", [this, ws] { app_.workspaces().activate(ws); }, 8.0);
	return true;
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
			add("Mark Reviewed", [](Rid, void*) { self->forget(menu_paths); });
			add("Not This Workspace's (Forget)", [](Rid, void*) { self->forget(menu_paths); });
		}
	};
	if (const Rid b = find_widget(root_, "wsch.reviewed"); b != R_INVALID_ID) {
		Rbutton_set_clicked_callback(b, [](Rid, void* u) {
			auto* self = static_cast<WorkspaceChanges*>(u);
			std::vector<fs::path> all;
			for (const Row& r : self->rows_)
				if (!r.other) all.emplace_back(r.path);
			self->forget(all);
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
			size_t mine = 0, other = 0;
			for (const Row& r : rows_) {
				std::string group = "other", rel = r.path;
				if (!r.other) {
					++mine;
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
			if (bytes > 0) summary += std::format(" \xC2\xB7 baselines {} KB", (bytes + 1023) / 1024);
			if (isolating_) summary += " \xC2\xB7 other workspaces share its folders: their changes are not counted here";
			set_text(find_widget(root_, "wsch.summary"), summary);
			Rwidget_set_enabled(find_widget(root_, "wsch.reviewed"), mine > 0 ? R_TRUE : R_FALSE);
			modal_->set_badge(mine > 0 ? std::to_string(mine) : std::string());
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
				std::fprintf(stderr, "changes:   %s %s base=%s%s%s\n", std::string(wsledger::origin_name(e.origin)).c_str(), e.path.c_str(),
					e.base == wsledger::Base::Blob ? "blob" : e.base == wsledger::Base::Absent ? "absent" : "none", e.binary ? " binary" : "",
					e.viewed.empty() ? "" : " viewed");
		}
		for (const Row& r : rows_)
			std::fprintf(stderr, "changes: sheet %s%c %s +%d -%d%s\n", r.other ? "other " : "", r.state, r.path.c_str(), r.added, r.removed, r.viewed ? " reviewed" : "");
	} else if (what == "show") {
		show();
	} else if (what.starts_with("forget:")) {
		forget({ fs::path(what.substr(7)) });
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
