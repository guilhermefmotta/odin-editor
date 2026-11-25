#include "git/git_studio.hpp"

#include "app/editor_app.hpp"
#include "claude/claude_sessions.hpp"
#include "core/files.hpp"
#include "core/raven.hpp"
#include "git/git.hpp"
#include "workspace/workspace.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <sstream>

namespace ed {

namespace {

constexpr size_t kMaxRowsPerSection = 2000;

void row_color(char letter, float& r, float& g, float& b) {
	switch (letter) {
	case 'A': r = 0.20f; g = 0.83f; b = 0.60f; break; // emerald
	case 'D': case 'C': r = 1.00f; g = 0.71f; b = 0.67f; break;
	case 'U': r = 0.22f; g = 0.74f; b = 0.97f; break; // cyan
	default: r = 0.98f; g = 0.75f; b = 0.14f; break;  // amber
	}
}

bool contains_ci(std::string_view haystack, std::string_view needle) {
	const auto it = std::search(haystack.begin(), haystack.end(), needle.begin(), needle.end(),
		[](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); });
	return needle.empty() || it != haystack.end();
}

} // namespace

void GitStudio::init() {
	const Rid page = app_.widget("sb.git");
	const std::string path = files::generic(app_.ui_dir() / "panels" / "git_studio.xml");
	root_ = Rwidget_create_from_xml_file(path.c_str());
	if (page == R_INVALID_ID || root_ == R_INVALID_ID) return;
	Rwidget_add_child(page, root_);
	Rslot_set_fill(root_, 1.0f);
	tree_ = find_widget(root_, "git.tree");
	message_ = find_widget(root_, "git.message");
	repo_ = find_widget(root_, "git.repo");
	branch_ = find_widget(root_, "git.branch");
	staged_ = find_widget(root_, "git.staged");
	output_ = find_widget(root_, "git.output");
	conflicts_chip_ = find_widget(root_, "git.conflicts.chip");
	conflicts_ = find_widget(root_, "git.conflicts");
	mergebar_ = find_widget(root_, "git.mergebar");
	Rtree_view_set_multi_select(tree_, R_TRUE);
	Rtree_view_set_activated_callback(tree_, &GitStudio::on_activated, this);
	Rtree_view_set_context_callback(tree_, &GitStudio::on_context, this);
	Rwidget_set_event_callback(tree_, &GitStudio::on_tree_event, this);
	Rtext_input_set_placeholder(message_, ("Commit message (" + CommandRegistry::display("Mod+Enter") + ")").c_str());
	update();
}

std::string GitStudio::message() const {
	const char* text = message_ != R_INVALID_ID ? Rtext_input_get_text(message_) : nullptr;
	return text ? text : "";
}

void GitStudio::clear_message() { Rtext_input_set_text(message_, ""); }
void GitStudio::set_output(const std::string& text) { set_text(output_, text); }

void GitStudio::set_operation(const std::string& line, const gitmodel::Operation& op, int conflicts) {
	set_visible(mergebar_, !line.empty());
	if (line.empty()) return;
	set_text(find_widget(root_, "git.op.line"), line);
	set_visible(find_widget(root_, "git.op.resolve"), conflicts > 0);
	set_visible(find_widget(root_, "git.op.claude"), conflicts > 0 && app_.claude().can_draft()); // only with a session to ask
	using Kind = gitmodel::Operation::Kind;
	const char* verb = op.kind == Kind::None ? "merge" : gitmodel::operation_verb(op.kind);
	std::string go = std::string("Continue ") + verb;
	if (op.kind == Kind::Rebase && op.total > 0) go += std::format(" ({}/{})", op.step, op.total);
	const Rid cont = find_widget(root_, "git.op.continue");
	Rbutton_set_text(cont, go.c_str());
	Rwidget_set_enabled(cont, conflicts == 0 ? R_TRUE : R_FALSE);
	set_class(cont, "t-emerald", conflicts == 0);
	Rbutton_set_text(find_widget(root_, "git.op.abort"), (std::string("Abort ") + verb).c_str());
	// conflicts without an operation (git stash pop / apply): nothing to continue or abort, resolve and stage
	set_visible(cont, op.active());
	set_visible(find_widget(root_, "git.op.abort"), op.active());
	// everything resolved in a merge: git's prepared message in the box, ready to commit
	if (conflicts == 0 && op.kind == Kind::Merge && !op.message.empty() && message().find_first_not_of(" \t\r\n") == std::string::npos) {
		std::string msg;
		std::istringstream in(op.message);
		for (std::string l; std::getline(in, l);) {
			if (!l.empty() && l.front() == '#') continue; // git's comments
			msg += l + "\n";
		}
		while (!msg.empty() && (msg.back() == '\n' || msg.back() == ' ')) msg.pop_back();
		Rtext_input_set_text(message_, msg.c_str());
	}
}

// ---------------------------------------------------------------------------
//  Filling
// ---------------------------------------------------------------------------

void GitStudio::update() {
	if (root_ == R_INVALID_ID) return;
	const gitmodel::RepoStatus& st = git_.status();
	if (!git_.in_repo()) {
		set_text(repo_, app_.workspace().has_folder() ? "Not a git repository" : "No folder open");
		Rbutton_set_text(branch_, "—");
	} else {
		std::string repo = "Repo: " + git_.repo_root().filename().string();
		if (st.ahead || st.behind) repo += std::format("   ↑{} ↓{}", st.ahead, st.behind);
		set_text(repo_, repo);
		Rbutton_set_text(branch_, (st.branch.empty() ? std::string("—") : st.branch).c_str());
	}
	set_visible(find_widget(root_, "git.repo.pick"), app_.workspace().roots().multi());
	const int conflicts = st.count_conflicts();
	set_visible(conflicts_chip_, conflicts > 0);
	set_text(conflicts_, std::format("{} Conflict{}", conflicts, conflicts == 1 ? "" : "s"));
	const int staged = st.count_staged();
	set_text(staged_, std::format("{} staged", staged));

	// the sections, rebuilt; the selection is kept by path
	std::vector<std::string> selected;
	for (const Row* row : selection()) selected.push_back(row->path);
	Rtree_view_clear_items(tree_);
	rows_.clear();
	struct SectionInfo {
		Section section;
		const char* title;
	};
	const SectionInfo sections[] = { { Section::Unmerged, "UNMERGED PATHS" }, { Section::Staged, "STAGED CHANGES" },
		{ Section::Modified, "MODIFIED" }, { Section::Untracked, "UNTRACKED" } };
	for (const auto& info : sections) {
		std::vector<const gitmodel::StatusEntry*> entries;
		for (const auto& e : st.entries) {
			const bool in = (info.section == Section::Unmerged && e.conflicted()) || (info.section == Section::Staged && e.staged()) ||
				(info.section == Section::Modified && e.modified()) || (info.section == Section::Untracked && e.untracked());
			if (in) entries.push_back(&e);
		}
		if (entries.empty()) continue;
		rows_.push_back({ info.section, "", true });
		const std::string title = std::format("{} ({})", info.title, entries.size());
		const Rid header = Rtree_view_add_item(tree_, R_INVALID_ID, title.c_str());
		Rtree_item_set_user_handle(header, &rows_.back());
		Rtree_item_set_expanded(header, R_TRUE);
		size_t shown = 0;
		for (const auto* e : entries) {
			if (++shown > kMaxRowsPerSection) {
				Rtree_view_add_item(tree_, header, std::format("… {} more", entries.size() - kMaxRowsPerSection).c_str());
				break;
			}
			char letter = e->badge();
			if (info.section == Section::Staged) letter = e->index == 'A' ? 'A' : e->index == 'D' ? 'D' : e->index == 'R' ? 'R' : 'M';
			else if (info.section == Section::Modified) letter = e->worktree == 'D' ? 'D' : 'M';
			rows_.push_back({ info.section, e->path, false });
			std::string text = e->orig_path.empty() ? std::format("{}   {}", letter, e->path)
													  : std::format("{}   {} ← {}", letter, e->path, e->orig_path);
			if (info.section == Section::Unmerged) text += "   \xC2\xB7 " + gitmodel::conflict_kind(*e); // both modified, deleted by them...
			const Rid item = Rtree_view_add_item(tree_, header, text.c_str());
			Rtree_item_set_user_handle(item, &rows_.back());
			if (Rid icon = app_.icons().for_file(e->path); icon != R_INVALID_ID) Rtree_item_set_icon(item, icon, 0, 0, 1, 1);
			float r, g, b;
			row_color(letter, r, g, b);
			Rtree_item_set_text_color(item, r, g, b, 1.0f);
			if (std::find(selected.begin(), selected.end(), e->path) != selected.end()) Rtree_item_set_selected(item, R_TRUE);
		}
	}
	if (rows_.empty() && git_.in_repo()) Rtree_view_add_item(tree_, R_INVALID_ID, "Working tree clean ✓");
}

// ---------------------------------------------------------------------------
//  Selection and actions
// ---------------------------------------------------------------------------

std::vector<const GitStudio::Row*> GitStudio::selection() const {
	std::vector<const Row*> rows;
	if (tree_ == R_INVALID_ID) return rows;
	const int count = Rtree_view_get_selection_count(tree_);
	for (int i = 0; i < count; ++i) {
		const Rid item = Rtree_view_get_selection(tree_, i);
		const auto* row = static_cast<const Row*>(Rtree_item_get_user_handle(item));
		if (!row) continue;
		if (row->is_header) {
			// a section header stands for every file in it
			for (const Row& r : rows_) {
				if (!r.is_header && r.section == row->section) rows.push_back(&r);
			}
		} else {
			rows.push_back(row);
		}
	}
	return rows;
}

void GitStudio::stage_selection() {
	std::vector<std::string> paths;
	for (const Row* r : selection()) {
		if (r->section != Section::Staged) paths.push_back(r->path);
	}
	git_.stage(std::move(paths));
}

void GitStudio::unstage_selection() {
	std::vector<std::string> paths;
	for (const Row* r : selection()) {
		if (r->section == Section::Staged) paths.push_back(r->path);
	}
	git_.unstage(std::move(paths));
}

void GitStudio::discard_selection() {
	std::vector<std::string> tracked, untracked;
	for (const Row* r : selection()) {
		if (r->section == Section::Modified) tracked.push_back(r->path);
		else if (r->section == Section::Untracked) untracked.push_back(r->path);
	}
	git_.discard(std::move(tracked), std::move(untracked));
}

void GitStudio::activate(const Row& row) {
	if (row.is_header) return;
	switch (row.section) {
	case Section::Unmerged: git_.resolve(row.path); break; // Git Studio steps aside for the resolver
	case Section::Staged: git_.open_diff(row.path, true, false); break;
	case Section::Modified: git_.open_diff(row.path, false, false); break;
	case Section::Untracked: git_.open_diff(row.path, false, true); break;
	}
}

void GitStudio::diff_selection() {
	const auto rows = selection();
	if (!rows.empty()) activate(*rows.front());
}

void GitStudio::on_activated(Rid, Rid item, void* user_data) {
	auto* self = static_cast<GitStudio*>(user_data);
	if (const auto* row = static_cast<const Row*>(Rtree_item_get_user_handle(item))) self->activate(*row);
}

int GitStudio::on_tree_event(Rid, const REvent* event, void* user_data) {
	auto* self = static_cast<GitStudio*>(user_data);
	if (event->type != R_EVENT_KEY_DOWN || event->modifiers & (R_MOD_CTRL | R_MOD_SUPER | R_MOD_ALT)) return R_FALSE;
	switch (event->key) {
	case R_KEY_S: self->stage_selection(); return R_TRUE;
	case R_KEY_U: self->unstage_selection(); return R_TRUE;
	case R_KEY_X: self->discard_selection(); return R_TRUE;
	case R_KEY_D: self->diff_selection(); return R_TRUE;
	default: return R_FALSE;
	}
}

void GitStudio::on_context(Rid, Rid, float x, float y, void* user_data) {
	auto* self = static_cast<GitStudio*>(user_data);
	if (self->menu_ == R_INVALID_ID) {
		self->menu_ = Rwidget_create(R_WIDGET_MENU);
		auto add = [self](const char* text, const char* action) { Rwidget_set_action(Rmenu_add_item(self->menu_, text), action); };
		add("Open Diff  (D)", "git.diff_selected");
		add("Stage  (S)", "git.stage_selected");
		add("Unstage  (U)", "git.unstage_selected");
		Rmenu_add_separator(self->menu_);
		add("Discard Changes...  (X)", "git.discard_selected");
	}
	Rmenu_open(self->menu_, self->app_.window(), x, y);
}

// ---------------------------------------------------------------------------
//  Branch picker
// ---------------------------------------------------------------------------

void GitStudio::open_branch_picker() {
	if (!git_.in_repo()) return;
	if (branches_popup_ == R_INVALID_ID) {
		const std::string path = files::generic(app_.ui_dir() / "panels" / "git_branches.xml");
		branches_popup_ = Rwidget_create_from_xml_file(path.c_str());
		if (branches_popup_ == R_INVALID_ID) return;
		branches_filter_ = find_widget(branches_popup_, "git.branches.filter");
		branches_list_ = find_widget(branches_popup_, "git.branches.list");
		Rtext_input_set_changed_callback(branches_filter_, &GitStudio::on_branch_filter, this);
		Rlist_view_set_activated_callback(branches_list_, &GitStudio::on_branch_activated, this);
		branches_drag_ = std::make_unique<Draggable>(Draggable::Kind::Popup, branches_popup_, std::initializer_list<Rid>{ branches_popup_ });
		app_.commands().add("git.branches.choose", "", "", [this] {
			const int selected = Rlist_view_get_selected(branches_list_);
			choose_branch(selected >= 0 ? selected : 0);
		});
	}
	Rtext_input_set_text(branches_filter_, "");
	branches_.clear();
	fill_branches();
	git_.load_branches([this](std::vector<gitmodel::Branch> list) {
		branches_.clear();
		for (auto& b : list) branches_.push_back({ std::move(b.name), b.remote, b.current });
		fill_branches();
	});
	int width = 0, height = 0;
	Rwindow_get_size(app_.window(), &width, &height);
	Rpopup_open(app_.window(), branches_popup_, static_cast<float>(width) * 0.5f - 180.0f, 90.0f, nullptr, nullptr);
	branches_drag_->reset();
	Rwidget_focus(branches_filter_);
}

void GitStudio::fill_branches() {
	const char* text = Rtext_input_get_text(branches_filter_);
	const std::string filter = text ? text : "";
	shown_branches_.clear();
	Rlist_view_clear_items(branches_list_);
	for (const auto& b : branches_) {
		if (!contains_ci(b.name, filter)) continue;
		shown_branches_.push_back(b);
		const std::string label = std::format("{}{}{}", b.current ? "● " : "   ", b.name, b.remote ? "   (remote)" : "");
		Rlist_view_add_item(branches_list_, label.c_str());
	}
	if (!shown_branches_.empty()) Rlist_view_set_selected(branches_list_, 0);
}

void GitStudio::choose_branch(int index) {
	if (index < 0 || index >= static_cast<int>(shown_branches_.size())) return;
	const BranchRow b = shown_branches_[static_cast<size_t>(index)];
	Rpopup_close(branches_popup_, 1);
	if (b.current) return;
	git_.checkout(b.name, b.remote);
}

void GitStudio::on_branch_filter(Rid, const char*, void* user_data) { static_cast<GitStudio*>(user_data)->fill_branches(); }

void GitStudio::on_branch_activated(Rid, int index, void* user_data) { static_cast<GitStudio*>(user_data)->choose_branch(index); }

} // namespace ed
