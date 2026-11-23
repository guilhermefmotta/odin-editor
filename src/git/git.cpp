#include "git/git.hpp"

#include "app/editor_app.hpp"
#include "app/layout.hpp"
#include "core/profile.hpp"
#include "core/files.hpp"
#include "core/raven.hpp"
#include "core/ui_kit.hpp"
#include "editor/document_manager.hpp"
#include "git/change_gutter.hpp"
#include "git/conflict_view.hpp"
#include "git/diff_view.hpp"
#include "git/git_blame.hpp"
#include "git/git_history.hpp"
#include "git/git_studio.hpp"
#include "workspace/explorer.hpp"
#include "workspace/workspace.hpp"

#include <format>
#include <unordered_map>

namespace ed {

namespace {

std::string trim_line(std::string text) {
	while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) text.pop_back();
	return text;
}

// the first line of git's message, for the status bar
std::string first_line(const ProcessResult& r) {
	std::string text = r.err.empty() ? r.out : r.err;
	const size_t nl = text.find('\n');
	if (nl != std::string::npos) text.resize(nl);
	return trim_line(text);
}

std::vector<std::string> git_argv(std::vector<std::string> args) {
	// no pager, no colors, paths as they are, never wait for a password prompt
	std::vector<std::string> argv = { "git", "--no-pager", "-c", "color.ui=false", "-c", "core.quotepath=off" };
	argv.insert(argv.end(), std::make_move_iterator(args.begin()), std::make_move_iterator(args.end()));
	return argv;
}

} // namespace

Git::Git(EditorApp& app) : Module(app) {}
Git::~Git() = default;

// ---------------------------------------------------------------------------
//  The serial queue
// ---------------------------------------------------------------------------

void Git::enqueue(Job job) {
	queue_.push_back(std::move(job));
	if (!running_) start_next();
}

void Git::start_next() {
	if (queue_.empty()) {
		running_ = false;
		return;
	}
	running_ = true;
	auto job = std::make_shared<Job>(std::move(queue_.front()));
	queue_.pop_front();
	std::weak_ptr<bool> alive = alive_;
	run_async([this, job, alive] {
		job->work();
		post_ui([this, job, alive] {
			if (alive.expired()) return;
			if (job->done) job->done();
			start_next();
		});
	});
}

void Git::run(std::vector<std::string> args, std::function<void(const ProcessResult&)> done, std::string input) {
	if (root_.empty()) return;
	auto result = std::make_shared<ProcessResult>();
	enqueue({ [result, argv = git_argv(std::move(args)), cwd = root_, input = std::move(input)] { *result = Process::run(argv, cwd, input); },
		[result, done = std::move(done)] {
			if (done) done(*result);
		} });
}

// a command that changes the repository: report, reload what changed on disk, refresh
void Git::run_mutation(std::vector<std::string> args, std::string what) {
	run(std::move(args), [this, what = std::move(what)](const ProcessResult& r) {
		if (!r.started) app_.status("git is not installed or not in PATH.");
		else if (r.exit_code != 0) app_.status("git {} failed: {}", what, first_line(r));
		else app_.status("git {}: {}", what, first_line(r).empty() ? std::string("done") : first_line(r));
		if (studio_) studio_->set_output(r.exit_code == 0 ? what + " ✓" : what + " failed");
		reload_clean_documents();
		refresh();
	});
}

// ---------------------------------------------------------------------------
//  Status
// ---------------------------------------------------------------------------

// The folder whose repository is shown: the one chosen in Git Studio, else the
// root of the current file (several roots may be several repositories).
fs::path Git::target_folder() const {
	const WorkspaceRoots& roots = app_.workspace().roots();
	for (const WorkspaceRoot& r : roots.list()) {
		if (!pinned_.empty() && files::same_path(r.path, pinned_)) return r.path;
	}
	return app_.workspace().current_root();
}

void Git::follow_current() {
	if (!files::same_path(target_folder(), last_folder_)) refresh();
}

void Git::refresh() {
	const fs::path folder = target_folder();
	if (!files::same_path(folder, last_folder_)) {
		// another repository: what is pending belongs to the old one
		last_folder_ = folder;
		++generation_;
		root_.clear();
		status_ = {};
		commits_.clear();
		if (history_) history_->reset();
	}
	if (folder.empty()) {
		apply_status({}, {}, {});
		return;
	}
	if (refresh_queued_) {
		refresh_again_ = true;
		return;
	}
	refresh_queued_ = true;
	struct Result {
		fs::path root;
		gitmodel::RepoStatus status;
		std::vector<gitmodel::Commit> commits;
	};
	auto result = std::make_shared<Result>();
	const int generation = generation_;
	enqueue({ [result, folder] {
		profile::Scope time("git.status (worker)");
		const ProcessResult top = Process::run(git_argv({ "rev-parse", "--show-toplevel" }), folder);
		if (!top.started || top.exit_code != 0) return;
		result->root = fs::path(trim_line(top.out));
		const ProcessResult st = Process::run(
			git_argv({ "--no-optional-locks", "status", "--porcelain=v2", "--branch", "-z" }), result->root);
		if (st.exit_code == 0) result->status = gitmodel::parse_status_v2(st.out);
	},
		[this, result, generation] {
			refresh_queued_ = false;
			if (generation == generation_) apply_status(result->root, std::move(result->status), std::move(result->commits));
			if (refresh_again_) {
				refresh_again_ = false;
				refresh();
			}
		} });
}

void Git::apply_status(const fs::path& root, gitmodel::RepoStatus status, std::vector<gitmodel::Commit> commits) {
	profile::Scope time("git.apply (UI)");
	root_ = root;
	status_ = std::move(status);
	commits_ = std::move(commits);

	// badges: paths relative to the workspace (the repository may be above or below it)
	std::unordered_map<std::string, char> badges;
	const Workspace& ws = app_.workspace();
	for (const auto& e : status_.entries) {
		const char badge = e.badge();
		if (!badge) continue;
		const std::string relative = ws.relative(root_ / fs::path(e.path));
		if (!relative.empty() && relative.front() != '/' && relative.find(':') == std::string::npos) badges[relative] = badge;
	}
	for (const auto& doc : app_.docs().all()) {
		char badge = 0;
		if (!doc->untitled() && !root_.empty()) {
			const std::string rel = files::relative_to(doc->path(), root_);
			for (const auto& e : status_.entries) {
				if (e.path == rel) badge = e.badge();
			}
		}
		doc->set_git_status(badge);
	}
	app_.explorer().set_git_statuses(std::move(badges));
	app_.refresh_chrome();
	if (studio_) studio_->update();
	if (history_) history_->on_status();
	if (blame_) blame_->on_status();
	if (gutter_) gutter_->on_status();
}

void Git::reload_clean_documents() {
	for (const auto& doc : app_.docs().all()) {
		if (!doc->modified() && doc->changed_on_disk()) app_.docs().reload_from_disk(*doc);
	}
}

// ---------------------------------------------------------------------------
//  Operations
// ---------------------------------------------------------------------------

void Git::stage(std::vector<std::string> paths) {
	if (paths.empty()) return;
	std::vector<std::string> args = { "add", "--" };
	args.insert(args.end(), paths.begin(), paths.end());
	run_mutation(std::move(args), "stage");
}

void Git::unstage(std::vector<std::string> paths) {
	if (paths.empty()) return;
	std::vector<std::string> args = { "restore", "--staged", "--" };
	args.insert(args.end(), paths.begin(), paths.end());
	run_mutation(std::move(args), "unstage");
}

void Git::discard(std::vector<std::string> tracked, std::vector<std::string> untracked) {
	const size_t count = tracked.size() + untracked.size();
	if (count == 0) return;
	const std::string what = count == 1 ? (tracked.empty() ? untracked.front() : tracked.front()) : std::format("{} files", count);
	if (!confirm(app_.window(), "Discard changes", "Discard the changes to " + what + "? This cannot be undone.")) return;
	if (!tracked.empty()) {
		std::vector<std::string> args = { "restore", "--worktree", "--" };
		args.insert(args.end(), tracked.begin(), tracked.end());
		run_mutation(std::move(args), "discard");
	}
	if (!untracked.empty()) {
		std::vector<std::string> args = { "clean", "-fdq", "--" };
		args.insert(args.end(), untracked.begin(), untracked.end());
		run_mutation(std::move(args), "delete untracked");
	}
}

void Git::stage_all() { run_mutation({ "add", "-A" }, "stage all"); }
void Git::unstage_all() { run_mutation({ "reset", "-q" }, "unstage all"); }

void Git::commit(const std::string& message) {
	if (status_.count_staged() == 0 && status_.count_conflicts() == 0) {
		app_.status("Nothing staged to commit.");
		return;
	}
	if (message.find_first_not_of(" \t\r\n") == std::string::npos) {
		app_.status("Write a commit message first.");
		return;
	}
	// the message goes through stdin: no quoting problem, any length
	run({ "commit", "-q", "-F", "-" }, [this](const ProcessResult& r) {
		if (r.exit_code == 0) {
			app_.status("Committed.");
			if (studio_) studio_->clear_message();
		} else {
			app_.status("git commit failed: {}", first_line(r));
		}
		refresh();
	}, message);
}

void Git::checkout(const std::string& branch, bool remote) {
	if (app_.docs().any_modified() && !confirm(app_.window(), "Switch branch", "Some files have unsaved changes. Switch anyway?")) return;
	if (remote) run_mutation({ "switch", "--track", branch }, "switch to " + branch);
	else run_mutation({ "switch", branch }, "switch to " + branch);
}

void Git::fetch() {
	app_.status("git fetch...");
	run_mutation({ "fetch", "--all", "--prune" }, "fetch");
}

void Git::pull() {
	app_.status("git pull...");
	run_mutation({ "pull", "--no-edit" }, "pull");
}

void Git::push() {
	app_.status("git push...");
	if (status_.upstream.empty() && !status_.branch.empty() && status_.branch != "(detached)") {
		run_mutation({ "push", "-u", "origin", status_.branch }, "push");
	} else {
		run_mutation({ "push" }, "push");
	}
}

void Git::merge_continue() {
	if (status_.count_conflicts() > 0) {
		app_.status("Resolve the {} conflict(s) first.", status_.count_conflicts());
		return;
	}
	run_mutation({ "commit", "--no-edit", "-q" }, "merge continue");
}

void Git::merge_abort() {
	if (!confirm(app_.window(), "Abort merge", "Abort the merge and go back to the state before it?")) return;
	run_mutation({ "merge", "--abort" }, "merge abort");
}

void Git::load_branches(std::function<void(std::vector<gitmodel::Branch>)> done) {
	run({ "for-each-ref", "--sort=-committerdate", "--format=%(refname)%1f%(HEAD)", "refs/heads", "refs/remotes" },
		[done = std::move(done)](const ProcessResult& r) { done(gitmodel::parse_branches(r.out)); });
}

void Git::open_diff(const std::string& path, bool staged, bool untracked) { diffs_->open(path, staged, untracked); }

void Git::open_conflicts(const std::string& path) { conflicts_->open(path); }

std::string Git::repo_relative_of_current(int* line) const {
	Document* doc = app_.docs().current();
	if (!doc || doc->untitled() || root_.empty()) return {};
	if (line) *line = doc->cursor().line;
	return files::relative_to(doc->path(), root_);
}

void Git::blame_current_line() {
	int line = 0;
	const std::string path = repo_relative_of_current(&line);
	if (path.empty()) {
		app_.status("Blame: the current file is not in a repository.");
		return;
	}
	const std::string range = std::format("{},{}", line + 1, line + 1);
	run({ "blame", "--porcelain", "-L", range, "--", path }, [this, line](const ProcessResult& r) {
		const auto blame = r.exit_code == 0 ? gitmodel::parse_blame_line(r.out) : std::nullopt;
		if (!blame) app_.status("Blame: {}", first_line(r).empty() ? "not committed yet" : first_line(r));
		else if (blame->hash.find_first_not_of('0') == std::string::npos) app_.status("Ln {}: not committed yet", line + 1);
		else app_.status("Ln {}: {} · {} · {} — {}", line + 1, blame->author, blame->date, blame->hash, blame->summary);
	});
}

// ---------------------------------------------------------------------------
//  Module
// ---------------------------------------------------------------------------

void Git::init() {
	studio_ = std::make_unique<GitStudio>(app_, *this);
	diffs_ = std::make_unique<DiffView>(app_, *this);
	conflicts_ = std::make_unique<ConflictView>(app_, *this);
	history_ = std::make_unique<GitHistory>(app_, *this);
	blame_ = std::make_unique<GitBlame>(app_, *this);
	gutter_ = std::make_unique<ChangeGutter>(app_, *this);
	studio_->init();
	diffs_->init();
	conflicts_->init();
	history_->init();

	// another workspace: the repositories of the new one (open tabs' blame and marks go with the old)
	app_.workspace().on_changed([this](bool switched) {
		if (switched) {
			pinned_.clear();
			if (blame_) blame_->reset();
			if (gutter_) gutter_->reset();
		}
		refresh();
	});

	auto& c = app_.commands();
	auto repo = [this] { return in_repo(); };
	c.add("git.choose_repo", "Git: Choose Repository...", "", [this] { choose_repo(); });
	c.add("git.refresh", "Git: Refresh", "", [this] { refresh(); });
	c.add("git.commit", "Git: Commit", "Mod+Enter", [this] {
		if (studio_) commit(studio_->message());
	}, repo);
	c.add("git.stage_all", "Git: Stage All", "", [this] { stage_all(); }, repo);
	c.add("git.unstage_all", "Git: Unstage All", "", [this] { unstage_all(); }, repo);
	c.add("git.fetch", "Git: Fetch", "", [this] { fetch(); }, repo);
	c.add("git.pull", "Git: Pull", "", [this] { pull(); }, repo);
	c.add("git.push", "Git: Push", "", [this] { push(); }, repo);
	c.add("git.checkout", "Git: Switch Branch...", "", [this] { studio_->open_branch_picker(); }, repo);
	c.add("git.merge_continue", "Git: Continue Merge", "", [this] { merge_continue(); }, repo);
	c.add("git.merge_abort", "Git: Abort Merge", "", [this] { merge_abort(); }, repo);
	c.add("git.diff_file", "Git: Diff Current File", "", [this] {
		const std::string path = repo_relative_of_current(nullptr);
		if (path.empty()) return;
		for (const auto& e : status_.entries) {
			if (e.path != path) continue;
			if (e.conflicted()) open_conflicts(path);
			else open_diff(path, !e.modified() && e.staged(), e.untracked());
			return;
		}
		app_.status("{} has no changes.", path);
	}, repo);
	c.add("git.blame_toggle", "Git: Toggle Blame", "Mod+Alt+L", [this] { blame_->toggle(); }, repo);
	c.add("git.blame_line", "Git: Blame Current Line", "", [this] { blame_->show_line_details(); }, repo);
	c.add("git.blame_commit", "Git: Show Commit of Current Line", "", [this] { blame_->open_line_commit(); }, repo);
	c.add("git.stage_selected", "Git: Stage Selection", "", [this] { studio_->stage_selection(); }, repo);
	c.add("git.unstage_selected", "Git: Unstage Selection", "", [this] { studio_->unstage_selection(); }, repo);
	c.add("git.discard_selected", "Git: Discard Selection", "", [this] { studio_->discard_selection(); }, repo);
	c.add("git.diff_selected", "Git: Diff Selection", "", [this] { studio_->diff_selection(); }, repo);
}

void Git::shutdown() {
	alive_.reset();
	queue_.clear();
}

// Several roots: which one Git Studio shows (else it follows the current file).
void Git::choose_repo() {
	const WorkspaceRoots& roots = app_.workspace().roots();
	if (!roots.multi()) {
		app_.status("The workspace has one folder.");
		return;
	}
	if (repo_menu_ != R_INVALID_ID) Rwidget_destroy(repo_menu_);
	repo_menu_ = Rwidget_create(R_WIDGET_MENU);
	auto add = [this](const std::string& text, size_t value) {
		const Rid item = Rmenu_add_item(repo_menu_, text.c_str());
		Rwidget_set_user_handle(item, reinterpret_cast<void*>(static_cast<uintptr_t>(value)));
		Rmenu_item_set_clicked_callback(item, [](Rid item, void* user_data) {
			auto* self = static_cast<Git*>(user_data);
			const size_t value = reinterpret_cast<uintptr_t>(Rwidget_get_user_handle(item));
			post_ui([self, value] {
				const WorkspaceRoots& rs = self->app_.workspace().roots();
				self->pinned_ = value == 0 || value > rs.size() ? fs::path() : rs.list()[value - 1].path;
				self->refresh();
			});
		}, this);
	};
	add("Follow the current file", 0);
	for (size_t i = 0; i < roots.size(); ++i) add(roots.list()[i].name + "   " + files::generic(roots.list()[i].path), i + 1);
	float x = 0, y = 0;
	Rwindow_get_mouse_position(app_.window(), &x, &y);
	Rmenu_open(repo_menu_, app_.window(), x, y);
}

} // namespace ed
