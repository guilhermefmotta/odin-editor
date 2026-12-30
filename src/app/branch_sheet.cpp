#include "app/branch_sheet.hpp"

#include "app/editor_app.hpp"
#include "ci/issue.hpp"
#include "core/files.hpp"
#include "core/modal_panel.hpp"
#include "core/process.hpp"
#include "core/raven.hpp"
#include "core/toast.hpp"
#include "flow/worktrees.hpp"
#include "git/git.hpp"
#include "session/sessions.hpp"

#include <format>

namespace ed {

namespace fs = std::filesystem;

namespace {

std::vector<std::string> split_list(const std::string& text) {
	std::vector<std::string> out;
	for (size_t at = 0; at <= text.size();) {
		const size_t end = std::min(text.find(',', at), text.size());
		std::string one = text.substr(at, end - at);
		while (!one.empty() && one.front() == ' ') one.erase(0, 1);
		while (!one.empty() && one.back() == ' ') one.pop_back();
		if (!one.empty()) out.push_back(one);
		at = end + 1;
	}
	return out;
}

} // namespace

BranchSheet::BranchSheet(EditorApp& app) : Module(app) {}
BranchSheet::~BranchSheet() = default;

void BranchSheet::init() {
	app_.commands().add("git.worktree_new", "Git: New Worktree on a Branch\xE2\x80\xA6 (and a session in it)", "", [this] {
		open(app_.git().target_folder(), [this](const fs::path& folder) { app_.sessions().new_session(folder, "maestro", ""); });
	});
}

void BranchSheet::shutdown() { *alive_ = false; }

std::string BranchSheet::text_of(Rid input) const {
	const char* raw = input != R_INVALID_ID ? Rtext_input_get_text(input) : nullptr;
	std::string s = raw ? raw : "";
	while (!s.empty() && s.back() == ' ') s.pop_back();
	while (!s.empty() && s.front() == ' ') s.erase(0, 1);
	return s;
}

bool BranchSheet::build() {
	if (modal_) return root_ != R_INVALID_ID;
	const Rid find = app_.widget("findwidget");
	const Rid overlay = find != R_INVALID_ID ? Rwidget_get_parent(find) : R_INVALID_ID;
	if (overlay == R_INVALID_ID) return false;
	modal_ = std::make_unique<ModalPanel>(overlay, files::generic(app_.ui_dir()), "New Branch Worktree", "branch", "worktree.content");
	modal_->set_size_policy("worktree", 0.42f, 0.66f);
	root_ = Rwidget_create_from_xml_file(files::generic(app_.ui_dir() / "panels" / "branch_sheet.xml").c_str());
	if (root_ == R_INVALID_ID) return false;
	Rwidget_add_child(modal_->content(), root_);
	Rslot_set_fill(root_, 1.0f);
	auto w = [this](const char* name) { return find_widget(root_, name); };
	repo_ = w("wt.repo");
	issue_ = w("wt.issue");
	name_ = w("wt.name");
	from_ = w("wt.from");
	setup_ = w("wt.setup");
	links_ = w("wt.links");
	status_ = w("wt.status");
	save_ = w("wt.save");
	cancel_ = w("wt.cancel");
	create_ = w("wt.create");
	for (Rid b : { save_, cancel_, create_ }) Rbutton_set_clicked_callback(b, &BranchSheet::on_button, this);
	for (Rid i : { issue_, name_, from_, setup_, links_ })
		Rtext_input_set_committed_callback(i, [](Rid, const char*, void* u) { post_ui([self = static_cast<BranchSheet*>(u)] { self->go(true); }); }, this);
	modal_->on_open = [this] { Rwidget_focus(name_); };
	return true;
}

void BranchSheet::open(const fs::path& folder, std::function<void(const fs::path&)> created) {
	if (is_remote_cwd(folder) || !flow::in_git_repo(folder)) {
		app_.toast().show(Toast::Kind::Info, "A branch worktree needs a git repository on this computer: " + files::generic(folder), {}, {}, 8.0);
		return;
	}
	if (!build()) return;
	if (busy_) { // one is being made: its sheet again
		modal_->open();
		return;
	}
	folder_ = folder;
	created_ = std::move(created);
	const int mine = ++generation_;
	set_text(repo_, files::generic(folder));
	for (Rid i : { issue_, name_, from_, setup_, links_ }) Rtext_input_set_text(i, "");
	modal_->open();
	// Create waits for it: saving the fields before they are filled would erase what was set up
	set_busy(true, " ");
	std::weak_ptr<bool> alive = alive_;
	run_async([this, alive, folder, mine] {
		const flow::WorktreeSetup s = flow::worktree_setup(folder);
		post_ui([this, alive, s, mine] {
			if (const auto a = alive.lock(); !a || !*a || mine != generation_) return;
			std::string links;
			for (const std::string& l : s.links) links += (links.empty() ? "" : ", ") + l;
			Rtext_input_set_text(setup_, s.command.c_str());
			Rtext_input_set_text(links_, links.c_str());
			set_busy(false, " ");
		});
	});
}

void BranchSheet::set_busy(bool busy, const std::string& status) {
	busy_ = busy;
	Rwidget_set_enabled(create_, busy ? R_FALSE : R_TRUE);
	Rwidget_set_enabled(save_, busy ? R_FALSE : R_TRUE);
	set_text(status_, status);
}

void BranchSheet::go(bool create) {
	if (busy_) return;
	const std::string name = text_of(name_), from = text_of(from_), issue = text_of(issue_);
	if (create && name.empty() && issue.empty()) {
		set_text(status_, "Name the branch, or give an issue's number.");
		Rwidget_focus(name_);
		return;
	}
	const flow::WorktreeSetup setup{ text_of(setup_), split_list(text_of(links_)) };
	set_busy(true, !create ? "Saving\xE2\x80\xA6" : setup.command.empty() ? "Making the worktree\xE2\x80\xA6" : "Making the worktree, then running the setup command\xE2\x80\xA6");
	std::weak_ptr<bool> alive = alive_;
	const auto created = created_;
	run_async_slow([this, alive, folder = folder_, name, from, setup, create, created, issue] {
		flow::WorktreeResult r;
		std::string branch = name, prompt;
		if (flow::set_worktree_setup(folder, setup, r.error) && create) {
			ci::Issue it;
			if (!issue.empty()) it = ci::fetch_issue(folder, issue, r.error);
			if (r.error.empty()) {
				if (branch.empty()) branch = ci::issue_branch(it);
				if (!issue.empty()) prompt = ci::issue_prompt(it);
				r = flow::make_branch_worktree(folder, branch, from);
			}
		}
		post_ui([this, alive, r, create, created, name = branch, prompt] {
			if (const auto a = alive.lock(); !a || !*a) return;
			set_busy(false, r.error.empty() ? std::string(" ") : r.error);
			if (!r.error.empty()) {
				if (!modal_->visible()) app_.toast().show(Toast::Kind::Error, "No worktree for " + name + ": " + r.error, {}, {}, 10.0);
				return;
			}
			modal_->close();
			if (!create) {
				app_.status("Saved: every new worktree of this repository gets it.");
				return;
			}
			std::fprintf(stderr, "[test] worktree: branch %s in %s\n", name.c_str(), r.top.c_str());
			if (!r.note.empty()) app_.toast().show(Toast::Kind::Error, "The worktree is ready, but " + r.note, {}, {}, 12.0);
			else app_.status("{} is in {}", name, r.top);
			if (created) created(fs::path(r.path));
			if (!prompt.empty()) app_.sessions().draft_prompt(prompt, fs::path(r.path));
		});
	});
}

void BranchSheet::on_button(Rid button, void* user_data) {
	auto* self = static_cast<BranchSheet*>(user_data);
	post_ui([self, button] {
		if (button == self->cancel_) self->modal_->close();
		else self->go(button == self->create_);
	});
}

void BranchSheet::test(const std::string& what) {
	if (what == "create" || what == "save") return go(what == "create");
	const size_t colon = what.find(':');
	if (colon == std::string::npos) return;
	const std::string field = what.substr(0, colon);
	const Rid input = field == "issue" ? issue_ : field == "name" ? name_ : field == "from" ? from_ : field == "setup" ? setup_ : field == "links" ? links_ : R_INVALID_ID;
	if (input != R_INVALID_ID) Rtext_input_set_text(input, what.substr(colon + 1).c_str());
}

} // namespace ed
