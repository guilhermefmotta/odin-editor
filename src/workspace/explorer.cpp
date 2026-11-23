#include "workspace/explorer.hpp"

#include "app/editor_app.hpp"
#include "app/layout.hpp"
#include "app/session.hpp"
#include "claude/claude_sessions.hpp"
#include "core/profile.hpp"
#include "core/config.hpp"
#include "core/files.hpp"
#include "core/process.hpp"
#include "core/ui_kit.hpp"
#include "editor/document_manager.hpp"
#include "features/global_search.hpp"
#include "git/git.hpp"
#include "lsp/lsp_manager.hpp"
#include "terminal/terminal_panel.hpp"
#include "workspace/workspace.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <format>

namespace ed {

namespace {

std::string parent_of(const std::string& path) {
	const size_t slash = path.rfind('/');
	return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

std::string leaf_of(const std::string& path) {
	const size_t slash = path.rfind('/');
	return slash == std::string::npos ? path : path.substr(slash + 1);
}

bool contains_ci(std::string_view haystack, std::string_view needle) {
	if (needle.empty()) return true;
	const auto it = std::search(haystack.begin(), haystack.end(), needle.begin(), needle.end(),
		[](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); });
	return it != haystack.end();
}

} // namespace

// ---------------------------------------------------------------------------
//  FILE EXPLORER: the workspace's folders, from the file index
// ---------------------------------------------------------------------------

class Explorer::WorkspaceSource : public TreeSource {
public:
	WorkspaceSource(EditorApp& app, const Explorer& explorer) : app_(app), explorer_(explorer) {}

	// folder (shown path) -> entry indexes; the Claude group's entries (root -1) left out
	// incremental while a scan appends batches to the same index; from scratch when it was replaced
	void index(bool force = false) {
		const auto& entries = app_.workspace().entries();
		size_t first = indexed_;
		if (force || entries.data() != indexed_data_ || entries.size() < indexed_) {
			children_.clear();
			first = 0;
		}
		for (size_t i = first; i < entries.size(); ++i) {
			const IndexEntry& e = entries[i];
			if (e.root >= 0) children_[parent_of(e.path)].push_back(static_cast<int>(i));
		}
		indexed_data_ = entries.data();
		indexed_ = entries.size();
	}

	std::vector<TreeRow> roots() override {
		if (!explorer_.filter_text_.empty()) return filtered();
		return children_of("");
	}
	std::vector<TreeRow> children(const TreeRow& parent) override { return children_of(parent.key); }

	char badge(const TreeRow& row) const override {
		const auto& git = explorer_.git_;
		if (const auto it = git.find(row.key); it != git.end()) return it->second;
		if (!row.is_dir) return 0;
		// a folder takes the color of a changed file inside it (no letter)
		const std::string prefix = row.key + "/";
		for (const auto& [path, s] : git) {
			if (path.compare(0, prefix.size(), prefix) == 0) return 'M';
		}
		return 0;
	}

private:
	TreeRow row_for(const IndexEntry& e) const {
		TreeRow row;
		row.key = e.path;
		row.label = leaf_of(e.path);
		row.is_dir = e.is_dir;
		row.path = app_.workspace().absolute(e.path);
		// a root of a multi-folder workspace: its own row, never merged with its child
		const bool root = app_.workspace().roots().multi() && e.path.find('/') == std::string::npos;
		if (e.is_dir && !root && !Workspace::skipped_dir(row.label)) {
			// a folder whose only child is a folder: one row, "a/b/c"
			const auto& entries = app_.workspace().entries();
			for (;;) {
				const auto it = children_.find(row.key);
				if (it == children_.end() || it->second.size() != 1) break;
				const IndexEntry& only = entries[static_cast<size_t>(it->second.front())];
				if (!only.is_dir || Workspace::skipped_dir(leaf_of(only.path))) break;
				row.key = only.path;
				row.label += "/" + leaf_of(only.path);
			}
			row.path = app_.workspace().absolute(row.key);
		}
		if (e.is_dir) {
			const auto it = children_.find(row.key);
			row.lazy = it != children_.end() && !it->second.empty();
		}
		return row;
	}

	std::vector<TreeRow> children_of(const std::string& folder) const {
		std::vector<TreeRow> rows;
		const auto it = children_.find(folder);
		if (it == children_.end()) return rows;
		const auto& entries = app_.workspace().entries();
		rows.reserve(it->second.size());
		for (int index : it->second) rows.push_back(row_for(entries[static_cast<size_t>(index)]));
		return rows;
	}

	// the filter: matching files (name or path) under their folders, shown open
	std::vector<TreeRow> filtered() const {
		constexpr size_t kMaxMatches = 2000;
		std::vector<TreeRow> top;
		size_t matches = 0;
		for (const IndexEntry& entry : app_.workspace().entries()) {
			const IndexEntry* e = &entry; // every file of the folders, searched or not
			if (e->is_dir || e->root < 0 || !contains_ci(e->path, explorer_.filter_text_)) continue;
			std::vector<TreeRow>* level = &top;
			size_t start = 0;
			for (size_t slash; (slash = e->path.find('/', start)) != std::string::npos; start = slash + 1) {
				const std::string so_far = e->path.substr(0, slash);
				auto it = std::find_if(level->begin(), level->end(), [&](const TreeRow& r) { return r.key == so_far; });
				if (it == level->end()) {
					TreeRow folder;
					folder.key = so_far;
					folder.label = leaf_of(so_far);
					folder.is_dir = true;
					folder.path = app_.workspace().absolute(so_far);
					level->push_back(std::move(folder));
					it = level->end() - 1;
				}
				level = &it->children;
			}
			TreeRow file;
			file.key = e->path;
			file.label = leaf_of(e->path);
			file.path = app_.workspace().absolute(e->path);
			level->push_back(std::move(file));
			if (++matches >= kMaxMatches) break;
		}
		return top;
	}

	EditorApp& app_;
	const Explorer& explorer_;
	std::unordered_map<std::string, std::vector<int>> children_;
	const IndexEntry* indexed_data_ = nullptr;
	size_t indexed_ = 0;
};

// ---------------------------------------------------------------------------
//  AI SESSIONS: what the sessions work in outside the workspace's folders
// ---------------------------------------------------------------------------

class Explorer::AiSource : public TreeSource {
public:
	explicit AiSource(EditorApp& app) : app_(app) {}

	std::vector<TreeRow> roots() override {
		std::vector<TreeRow> rows;
		const auto& projects = app_.claude().working_projects();
		for (size_t i = 0; i < projects.size(); ++i) {
			const auto& p = projects[i];
			TreeRow row;
			const bool outside = p.root.empty();
			row.kind = outside ? kAiOutside : kAiProject;
			row.tag = static_cast<int>(i);
			row.key = outside ? std::string("outside") : "p:" + files::generic(p.root);
			row.path = p.root;
			row.is_dir = true;
			row.lazy = outside ? !p.outside.empty() : true;
			row.icon = p.worktree ? "git" : "folder";
			row.label = p.name;
			if (outside) row.label += std::format("   {} file{}", p.outside.size(), p.outside.size() == 1 ? "" : "s");
			else {
				if (!p.branch.empty()) row.label += "   \xE2\x8E\x87 " + p.branch; // ⎇ branch
				if (p.changed > 0) row.label += std::format("   +{} \xE2\x88\x92{}", p.added, p.removed);
			}
			// a session busy in it: a dot (working), a diamond (waiting for you)
			if (p.status == claude::Status::Working) {
				row.label = "\xE2\x97\x8F " + row.label;
				row.color = 0x38BDF8;
			} else if (p.status == claude::Status::Waiting) {
				row.label = "\xE2\x97\x86 " + row.label;
				row.color = 0xFBBF24;
			}
			rows.push_back(std::move(row));
		}
		return rows;
	}

	std::vector<TreeRow> children(const TreeRow& parent) override {
		std::vector<TreeRow> rows;
		if (parent.kind == kAiOutside) {
			const auto& projects = app_.claude().working_projects();
			if (parent.tag < 0 || static_cast<size_t>(parent.tag) >= projects.size()) return rows;
			for (const fs::path& f : projects[static_cast<size_t>(parent.tag)].outside) {
				TreeRow row;
				row.kind = kAiFile;
				row.key = "f:" + files::generic(f);
				row.label = files::generic(f);
				row.path = f;
				row.icon = "";
				rows.push_back(std::move(row));
			}
			return rows;
		}
		// a project or a folder of it: read from disk when opened (not in the workspace's index)
		for (const auto& entry : files::list(parent.path)) {
			const std::string name = entry.path().filename().string();
			if (name == ".git" || name == ".DS_Store") continue;
			std::error_code error;
			TreeRow row;
			row.is_dir = entry.is_directory(error);
			row.lazy = row.is_dir;
			row.kind = row.is_dir ? kAiDir : kAiFile;
			row.tag = parent.tag;
			row.key = (row.is_dir ? "d:" : "f:") + files::generic(entry.path());
			row.label = name;
			row.path = entry.path();
			rows.push_back(std::move(row));
		}
		return rows;
	}

private:
	EditorApp& app_;
};

// ---------------------------------------------------------------------------
//  Setup
// ---------------------------------------------------------------------------

Explorer::Explorer(EditorApp& app) : Module(app) {}
Explorer::~Explorer() = default;

void Explorer::init() {
	filter_ = app_.widget("explorer.filter");
	root_label_ = app_.widget("explorer.root");
	branch_label_ = app_.widget("explorer.branch");
	Rtext_input_set_changed_callback(filter_, &Explorer::on_filter_changed, this);

	files_source_ = std::make_unique<WorkspaceSource>(app_, *this);
	ai_source_ = std::make_unique<AiSource>(app_);
	files_ = std::make_unique<FileTreeView>(app_, app_.widget("explorer"), *files_source_);
	ai_ = std::make_unique<FileTreeView>(app_, app_.widget("ai.tree"), *ai_source_);
	auto open = [this](const TreeRow& row) {
		if (!row.path.empty()) app_.docs().open(row.path);
	};
	files_->on_open = open;
	ai_->on_open = open;
	// copy path, send to Claude... act on the tree last used
	files_->on_select = [this] { last_focus_ = files_.get(); };
	ai_->on_select = [this] { last_focus_ = ai_.get(); };
	files_->on_context = [this](const TreeRow*, float x, float y) {
		last_focus_ = files_.get();
		open_context_menu(x, y);
	};
	ai_->on_context = [this](const TreeRow* row, float x, float y) {
		last_focus_ = ai_.get();
		if (row) open_ai_menu(*row, x, y);
	};
	build_sections();
	app_.workspace().on_indexed([this] { rebuild(); });

	auto& c = app_.commands();
	c.add("explorer.new_file", "New File in Explorer...", "", [this] { new_entry(false); });
	c.add("explorer.new_folder", "New Directory...", "", [this] { new_entry(true); });
	c.add("explorer.rename", "Rename File...", "", [this] { rename_selected(); });
	c.add("explorer.delete", "Delete File...", "", [this] { delete_selected(); });
	c.add("explorer.refresh", "Refresh Explorer", "", [this] { app_.workspace().reindex(); });
	c.add("explorer.collapse", "Collapse Folders", "", [this] {
		files_->collapse_all();
		ai_->collapse_all();
	});
	c.add("explorer.copy_path", "Copy Path of Selection", "", [this] {
		if (const TreeRow* r = selected(); r && !r->path.empty()) Rclipboard_set_text(files::generic(r->path).c_str());
	});
	c.add("explorer.claude_here", "New Claude Session in Selected Folder", "", [this] {
		if (const TreeRow* r = selected(); r && !r->path.empty()) {
			std::error_code error;
			app_.claude().new_session(fs::is_directory(r->path, error) ? r->path : r->path.parent_path());
		}
	});
	c.add("explorer.send_to_claude", "Send Selection to Claude", "", [this] {
		if (const TreeRow* r = selected(); r && !r->path.empty()) app_.claude().send_paths({ r->path });
	});
	c.add("explorer.copy_relative", "Copy Relative Path", "", [this] {
		if (const TreeRow* r = selected()) Rclipboard_set_text((last_focus_ == ai_.get() ? files::generic(r->path) : r->key).c_str());
	});
	c.add("explorer.reveal", "Reveal Current File in Explorer", "", [this] {
		if (Document* doc = app_.docs().current(); doc && !doc->untitled()) {
			app_.layout().show_explorer(true);
			set_collapsed(kFiles, false, true);
			reveal(app_.workspace().relative(doc->path()));
		}
	});
	c.add("explorer.search_here", "Search in Folder", "", [this] { app_.commands().run("search.show"); });

	// sections
	c.add("explorer.section.files", "Explorer: Toggle File Explorer Section", "", [this] { set_collapsed(kFiles, !sections_[kFiles].collapsed, true); });
	c.add("explorer.section.ai", "Explorer: Toggle AI Sessions Section", "", [this] { set_collapsed(kAi, !sections_[kAi].collapsed, true); });
	c.add("explorer.section.outline", "Explorer: Toggle Outline Section", "", [this] {
		set_collapsed(kOutline, !sections_[kOutline].collapsed, true);
	});
	c.add("explorer.ai_search", "AI Sessions: Include in Search", "", [this] {
		set_searched(1, !app_.workspace().searched(Workspace::Scope::Claude));
	});
	c.add("explorer.files_search", "File Explorer: Include in Search", "", [this] {
		set_searched(0, !app_.workspace().searched(Workspace::Scope::Folders));
	});

	// AI SESSIONS: the project right-clicked
	auto project = [this]() -> const ClaudeSessions::WorkingProject* {
		const auto& list = app_.claude().working_projects();
		return ai_target_ >= 0 && static_cast<size_t>(ai_target_) < list.size() ? &list[static_cast<size_t>(ai_target_)] : nullptr;
	};
	c.add("explorer.ai_terminal", "AI Sessions: Open in Terminal", "", [this, project] {
		if (const auto* p = project(); p && !p->root.empty()) app_.terminal().open(p->name, {}, p->root);
	});
	c.add("explorer.ai_reveal", "AI Sessions: Reveal", "", [project] {
		const auto* p = project();
		if (!p) return;
		const fs::path target = p->root.empty() ? (p->outside.empty() ? fs::path() : p->outside.front()) : p->root;
		if (target.empty()) return;
#ifdef __APPLE__
		std::vector<std::string> argv = { "open", "-R", files::generic(target) };
#elif defined(_WIN32)
		std::vector<std::string> argv = { "explorer", "/select," + target.string() };
#else
		std::vector<std::string> argv = { "xdg-open", files::generic(target.parent_path()) };
#endif
		run_async([argv] { Process::run(argv, {}); });
	});
	c.add("explorer.ai_diff", "AI Sessions: Diff All", "", [this, project] {
		if (const auto* p = project(); p && !p->root.empty()) app_.claude().diff_project(*p);
	});
	c.add("explorer.ai_keep", "AI Sessions: Keep in Workspace", "", [this, project] {
		if (const auto* p = project(); p && !p->root.empty()) app_.claude().keep_project(*p);
	});
	c.add("explorer.ai_remove_worktree", "AI Sessions: Remove Worktree...", "", [this, project] {
		if (const auto* p = project(); p && p->worktree) app_.claude().remove_worktree(*p);
	});
}

// ---------------------------------------------------------------------------
//  Sections
// ---------------------------------------------------------------------------

void Explorer::build_sections() {
	splitter_ = app_.widget("explorer.sections");
	strip_ = app_.widget("explorer.strip");
	for (SectionUi& s : sections_) {
		s.pane = app_.widget(std::format("sec.{}", s.id).c_str());
		s.head = app_.widget(std::format("sec.{}.bar", s.id).c_str());
		s.strip_head = app_.widget(std::format("sec.{}.strip", s.id).c_str());
	}
	// a section's "Search" checkboxes (its header, its strip row) switch its scope
	for (SectionUi& s : sections_) {
		if (s.scope < 0) continue;
		s.search = app_.widget(std::format("sec.{}.search", s.id).c_str());
		s.strip_search = app_.widget(std::format("sec.{}.search2", s.id).c_str());
		for (Rid box : { s.search, s.strip_search }) {
			if (box == R_INVALID_ID) continue;
			Rwidget_set_user_handle(box, &s);
			Rcheckbox_set_changed_callback(box, [](Rid box_id, int checked, void* user_data) {
				auto* self = static_cast<Explorer*>(user_data);
				const auto* section = static_cast<const SectionUi*>(Rwidget_get_user_handle(box_id));
				if (section) self->set_searched(section->scope, checked != 0);
			}, this);
		}
	}
	// AI SESSIONS starts closed until a session works somewhere
	sections_[kAi].collapsed = true;
	update_headers();
}

void Explorer::set_collapsed(Section section, bool collapsed, bool by_user) {
	SectionUi& s = sections_[section];
	if (by_user) s.touched = true;
	if (s.collapsed == collapsed) return;
	s.collapsed = collapsed;
	update_headers();
	if (by_user && app_.workspace().has_folder()) app_.session().save_tabs(app_.workspace().key());
}

void Explorer::update_headers() {
	const bool ai_enabled = app_.config().claude_show_in_explorer;
	const size_t projects = app_.claude().working_projects().size();
	sections_[kFiles].count = std::to_string(app_.workspace().files().size());
	sections_[kAi].count = std::to_string(projects);
	sections_[kOutline].count.clear();
	bool any_open = false;
	for (int i = 0; i < kSections; ++i) {
		SectionUi& s = sections_[static_cast<size_t>(i)];
		const bool hidden = i == kAi && !ai_enabled;
		const bool open = !hidden && !s.collapsed;
		any_open = any_open || open;
		set_visible(s.pane, open);
		set_visible(s.strip_head, !hidden && s.collapsed);
		set_text(app_.widget(std::format("sec.{}.label", s.id).c_str()), std::format("\xE2\x96\xBC  {}", s.title));  // ▾
		set_text(app_.widget(std::format("sec.{}.label2", s.id).c_str()), std::format("\xE2\x96\xB6  {}", s.title)); // ▸
		set_text(app_.widget(std::format("sec.{}.count", s.id).c_str()), s.count);
		set_text(app_.widget(std::format("sec.{}.count2", s.id).c_str()), s.count);
	}
	for (ExtraSection& x : extras_) {
		any_open = any_open || !x.collapsed;
		set_visible(x.pane, !x.collapsed);
		set_visible(x.strip_head, x.collapsed);
		set_text(x.label, std::format("\xE2\x96\xBC  {}", x.title));
		set_text(x.label2, std::format("\xE2\x96\xB6  {}", x.title));
		set_text(x.count_label, x.count);
		set_text(x.count_label2, x.count);
	}
	// every section collapsed: the strip of headers is all there is
	set_visible(splitter_, any_open);
	for (const SectionUi& s : sections_) {
		if (s.scope < 0) continue;
		const int on = app_.workspace().searched(static_cast<Workspace::Scope>(s.scope)) ? R_TRUE : R_FALSE;
		for (Rid box : { s.search, s.strip_search }) {
			if (box != R_INVALID_ID && Rcheckbox_is_checked(box) != on) Rcheckbox_set_checked(box, on);
		}
	}
}

void Explorer::set_searched(int scope, bool included) {
	Workspace& ws = app_.workspace();
	const auto which = static_cast<Workspace::Scope>(scope);
	if (ws.searched(which) == included) return;
	ws.set_searched(which, included);
	if (ws.has_folder()) app_.session().save_tabs(ws.key());
	update_headers();
	const std::string message = ws.searches_anything()
		? std::format("{} {} search.", sections_[static_cast<size_t>(scope == 0 ? kFiles : kAi)].title, included ? "is in" : "is out of")
		: std::string(Workspace::kNothingSearched);
	app_.status("{}", message);
}

Explorer::ExtraSection* Explorer::extra(const std::string& id) {
	for (ExtraSection& x : extras_) {
		if (x.id == id) return &x;
	}
	return nullptr;
}

void Explorer::add_section(const std::string& id, const std::string& title, Rid content, const std::string& toggle_command) {
	if (splitter_ == R_INVALID_ID || strip_ == R_INVALID_ID || extra(id)) return;
	auto escape = [](const std::string& text) {
		std::string out;
		for (char c : text) {
			if (c == '&') out += "&amp;";
			else if (c == '<') out += "&lt;";
			else if (c == '>') out += "&gt;";
			else if (c == '"') out += "&quot;";
			else out += c;
		}
		return out;
	};
	const std::string command = escape(toggle_command);
	const std::string pane_xml = std::format(
		R"(<VBox Slot.Fill="2">
			<HBox Spacing="4" Slot.Padding="6,6,10,2">
				<Button Style="Flat" OnClicked="{}" Slot.Fill="1" Tooltip="Collapse / expand"><Label Name="x.label" Class="section"/></Button>
				<Label Name="x.count" Class="dim" FontSize="11" Slot.VAlign="Center"/>
			</HBox>
		</VBox>)", command);
	const std::string strip_xml = std::format(
		R"(<HBox Spacing="4" Slot.Padding="6,4,10,2" Visibility="Collapsed">
			<Button Style="Flat" OnClicked="{}" Slot.Fill="1" Tooltip="Expand"><Label Name="x.label" Class="section"/></Button>
			<Label Name="x.count" Class="dim" FontSize="11" Slot.VAlign="Center"/>
		</HBox>)", command);
	ExtraSection x;
	x.id = id;
	x.title = title;
	x.pane = Rwidget_create_from_xml(pane_xml.c_str(), pane_xml.size());
	x.strip_head = Rwidget_create_from_xml(strip_xml.c_str(), strip_xml.size());
	if (x.pane == R_INVALID_ID || x.strip_head == R_INVALID_ID) return;
	x.label = Rwidget_find(x.pane, "x.label");
	x.count_label = Rwidget_find(x.pane, "x.count");
	x.label2 = Rwidget_find(x.strip_head, "x.label");
	x.count_label2 = Rwidget_find(x.strip_head, "x.count");
	Rwidget_add_child(x.pane, content);
	Rslot_set_fill(content, 1.0f);
	// above OUTLINE / SYMBOLS, after the other panels
	const int outline_index = [&] {
		for (int i = 0; i < Rwidget_get_child_count(splitter_); ++i) {
			if (Rwidget_get_child(splitter_, i) == sections_[kOutline].pane) return i;
		}
		return Rwidget_get_child_count(splitter_);
	}();
	Rwidget_insert_child(splitter_, x.pane, outline_index);
	const int strip_index = [&] {
		for (int i = 0; i < Rwidget_get_child_count(strip_); ++i) {
			if (Rwidget_get_child(strip_, i) == sections_[kOutline].strip_head) return i;
		}
		return Rwidget_get_child_count(strip_);
	}();
	Rwidget_insert_child(strip_, x.strip_head, strip_index);
	extras_.push_back(std::move(x));
	update_headers();
}

void Explorer::remove_section(const std::string& id) {
	for (auto it = extras_.begin(); it != extras_.end(); ++it) {
		if (it->id != id) continue;
		if (Rwidget_is_valid(it->pane)) Rwidget_destroy(it->pane);
		if (Rwidget_is_valid(it->strip_head)) Rwidget_destroy(it->strip_head);
		extras_.erase(it);
		update_headers();
		return;
	}
}

void Explorer::set_section_count(const std::string& id, const std::string& count) {
	if (ExtraSection* x = extra(id); x && x->count != count) {
		x->count = count;
		set_text(x->count_label, count);
		set_text(x->count_label2, count);
	}
}

void Explorer::set_section_collapsed(const std::string& id, bool collapsed) {
	if (ExtraSection* x = extra(id); x && x->collapsed != collapsed) {
		x->collapsed = collapsed;
		update_headers();
	}
}

bool Explorer::section_collapsed(const std::string& id) const {
	for (const ExtraSection& x : extras_) {
		if (x.id == id) return x.collapsed;
	}
	return true;
}

std::string Explorer::sections_state() const {
	std::string out;
	for (const SectionUi& s : sections_) {
		float x = 0, y = 0, w = 0, h = 0;
		if (s.pane != R_INVALID_ID) Rwidget_get_rect(s.pane, &x, &y, &w, &h);
		if (!out.empty()) out += ';';
		out += std::format("{},{},{}", s.collapsed ? 1 : 0, s.touched ? 1 : 0, static_cast<int>(h));
	}
	return out;
}

void Explorer::apply_sections_state(std::string_view state) {
	size_t i = 0;
	while (!state.empty() && i < sections_.size()) {
		const size_t semi = state.find(';');
		const std::string part(state.substr(0, semi));
		state = semi == std::string_view::npos ? std::string_view() : state.substr(semi + 1);
		int collapsed = 0, touched = 0, height = 0;
		if (std::sscanf(part.c_str(), "%d,%d,%d", &collapsed, &touched, &height) >= 2) {
			SectionUi& s = sections_[i];
			s.collapsed = collapsed != 0;
			s.touched = touched != 0;
			// the splitter's weights are pane sizes in logical units once it was dragged: the same here
			if (height > 20 && s.pane != R_INVALID_ID) Rslot_set_fill(s.pane, static_cast<float>(height));
		}
		++i;
	}
	update_headers();
}

// ---------------------------------------------------------------------------
//  Trees
// ---------------------------------------------------------------------------

void Explorer::rebuild() {
	profile::Scope time("explorer.rebuild");
	Workspace& ws = app_.workspace();
	set_text(root_label_, ws.display_name());
	set_text(branch_label_, app_.git().branch());
	files_source_->index();
	// several roots: each one starts open
	std::vector<std::string> open;
	if (ws.roots().multi() && filter_text_.empty()) {
		for (const WorkspaceRoot& r : ws.roots().list()) open.push_back(r.name);
	}
	files_->rebuild(open);
	refresh_claude();
}

void Explorer::refresh_claude() {
	if (!ai_) return;
	ai_->rebuild();
	// a session started working somewhere: the section opens, unless the user closed it
	SectionUi& s = sections_[kAi];
	// (and stays closed while empty)
	if (!s.touched) s.collapsed = ai_->top_level_count() == 0;
	update_headers();
}

void Explorer::reveal(std::string_view relative_path) {
	if (!filter_text_.empty()) return;
	const std::string path(relative_path);
	std::vector<std::string> chain;
	size_t start = 0;
	for (size_t slash; (slash = path.find('/', start)) != std::string::npos; start = slash + 1) chain.push_back(path.substr(0, slash));
	chain.push_back(path);
	files_->reveal(chain);
}

void Explorer::set_git_statuses(std::unordered_map<std::string, char> statuses) {
	profile::Scope time("explorer.badges");
	git_ = std::move(statuses);
	files_->refresh_badges();
	set_text(branch_label_, app_.git().branch());
}

void Explorer::on_filter_changed(Rid, const char* text, void* user_data) {
	auto* self = static_cast<Explorer*>(user_data);
	self->filter_text_ = text ? text : "";
	// a pause in typing rebuilds the tree once
	self->filter_timer_.start(0.12, false, [self] {
		self->files_source_->index();
		self->files_->rebuild();
	});
}

// ---------------------------------------------------------------------------
//  File operations (FILE EXPLORER)
// ---------------------------------------------------------------------------

const TreeRow* Explorer::selected() const {
	if (last_focus_ == ai_.get()) {
		if (const TreeRow* r = ai_->selected()) return r;
	}
	if (const TreeRow* r = files_->selected()) return r;
	return ai_->selected();
}

std::string Explorer::target_folder() const {
	const TreeRow* row = files_->selected();
	if (!row) return "";
	return row->is_dir ? row->key : parent_of(row->key);
}

void Explorer::new_entry(bool folder) {
	Workspace& ws = app_.workspace();
	if (!ws.has_folder()) return;
	const std::string where = target_folder();
	const auto name = prompt_text(app_.window(), folder ? "New folder" : "New file",
		where.empty() ? "In the workspace root" : "In " + where, "");
	if (!name || name->empty()) return;
	const std::string relative = where.empty() ? *name : where + "/" + *name;
	const fs::path path = ws.absolute(relative);
	std::error_code error;
	if (fs::exists(path, error)) {
		app_.status("{} already exists.", relative);
		return;
	}
	if (folder) fs::create_directories(path, error);
	else {
		fs::create_directories(path.parent_path(), error);
		files::write(path, "");
	}
	ws.reindex();
	if (!folder) app_.docs().open(path);
}

// a root of a multi-folder workspace (renaming or deleting it would touch the project itself)
bool Explorer::is_root(const TreeRow& row) const {
	return app_.workspace().roots().multi() && row.key.find('/') == std::string::npos;
}

void Explorer::rename_selected() {
	const TreeRow* selected_row = files_->selected();
	if (!selected_row || last_focus_ == ai_.get()) {
		if (last_focus_ == ai_.get()) app_.status("That is in AI SESSIONS: keep it in the workspace (right click) to rename files here.");
		return;
	}
	const TreeRow row = *selected_row;
	if (is_root(row)) {
		app_.status("{} is a folder of the workspace: \"Remove Folder from Workspace\" takes it out.", row.key);
		return;
	}
	const auto name = prompt_text(app_.window(), "Rename", row.key, leaf_of(row.key));
	if (!name || name->empty() || *name == leaf_of(row.key)) return;
	const std::string parent = parent_of(row.key);
	const fs::path from = app_.workspace().absolute(row.key);
	const fs::path to = app_.workspace().absolute(parent.empty() ? *name : parent + "/" + *name);
	std::error_code exists_error;
	if (fs::exists(to, exists_error)) {
		app_.status("Cannot rename: {} already exists", files::generic(to));
		return;
	}
	const std::string old_stem = from.stem().string();
	// the language servers update the references first (imports, `mod` lines), then the file moves
	app_.lsp().will_rename(from, to, [this, from, to, old_stem](bool handled) {
		std::error_code error;
		fs::rename(from, to, error);
		if (error) {
			app_.status("Cannot rename: {}", error.message());
			return;
		}
		app_.docs().path_renamed(from, &to);
		app_.lsp().did_rename(from, to);
		app_.workspace().reindex();
		app_.git().refresh();
		if (handled) {
			app_.status("Renamed to {}; references updated by the language server", files::generic(to.filename()));
			return;
		}
		// no server for it: show where the old name is used, to update by hand
		app_.global_search().search_for(old_stem, true);
		app_.status("Renamed to {}; no language server updated references: search results for \"{}\"", files::generic(to.filename()), old_stem);
	});
}

void Explorer::delete_selected() {
	const TreeRow* selected_row = files_->selected();
	if (!selected_row || last_focus_ == ai_.get()) {
		if (last_focus_ == ai_.get()) app_.status("That is in AI SESSIONS: keep it in the workspace (right click) to delete files here.");
		return;
	}
	const TreeRow row = *selected_row;
	if (is_root(row)) {
		app_.status("{} is a folder of the workspace: \"Remove Folder from Workspace\" takes it out.", row.key);
		return;
	}
	if (!confirm(app_.window(), "Delete", "Delete " + row.key + (row.is_dir ? " and everything in it?" : "?"))) return;
	const fs::path path = app_.workspace().absolute(row.key);
	std::error_code error;
	fs::remove_all(path, error);
	if (error) {
		app_.status("Cannot delete: {}", error.message());
		return;
	}
	app_.docs().path_renamed(path, nullptr);
	app_.workspace().reindex();
}

void Explorer::open_context_menu(float x, float y) {
	if (menu_ == R_INVALID_ID) {
		menu_ = Rwidget_create(R_WIDGET_MENU);
		auto add = [this](const char* text, const char* action) { Rwidget_set_action(Rmenu_add_item(menu_, text), action); };
		add("New File...", "explorer.new_file");
		add("New Folder...", "explorer.new_folder");
		Rmenu_add_separator(menu_);
		add("Rename...", "explorer.rename");
		add("Delete", "explorer.delete");
		Rmenu_add_separator(menu_);
		add("Copy Path", "explorer.copy_path");
		add("Copy Relative Path", "explorer.copy_relative");
		add("Search in Folder", "explorer.search_here");
		Rmenu_add_separator(menu_);
		add("Add Folder to Workspace...", "workspace.add_folder");
		add("Remove Folder from Workspace...", "workspace.remove_folder");
		Rmenu_add_separator(menu_);
		add("Send to Claude", "explorer.send_to_claude");
		add("New Claude Session Here", "explorer.claude_here");
	}
	Rmenu_open(menu_, app_.window(), x, y);
}

void Explorer::open_ai_menu(const TreeRow& row, float x, float y) {
	if (ai_menu_ != R_INVALID_ID) Rwidget_destroy(ai_menu_);
	ai_menu_ = Rwidget_create(R_WIDGET_MENU);
	auto add = [this](const char* text, const char* action) {
		const Rid item = Rmenu_add_item(ai_menu_, text);
		Rwidget_set_action(item, action);
		return item;
	};
	ai_target_ = row.tag;
	const auto& projects = app_.claude().working_projects();
	const ClaudeSessions::WorkingProject* p =
		row.tag >= 0 && static_cast<size_t>(row.tag) < projects.size() ? &projects[static_cast<size_t>(row.tag)] : nullptr;
	if (row.kind == kAiProject && p) {
		add("Open in Terminal", "explorer.ai_terminal");
		add("Reveal", "explorer.ai_reveal");
		add("Diff All", "explorer.ai_diff");
		add("Keep in Workspace", "explorer.ai_keep");
		if (p->worktree) add("Remove Worktree...", "explorer.ai_remove_worktree");
	} else if (row.kind == kAiOutside) {
		add("Reveal", "explorer.ai_reveal");
	} else {
		add("Copy Path", "explorer.copy_path");
		add("Send to Claude", "explorer.send_to_claude");
		add("New Claude Session Here", "explorer.claude_here");
	}
	Rmenu_add_separator(ai_menu_);
	const Rid search = add("Include in Search", "explorer.ai_search");
	Rmenu_item_set_checkable(search, R_TRUE);
	Rmenu_item_set_checked(search, app_.workspace().searched(Workspace::Scope::Claude));
	Rmenu_open(ai_menu_, app_.window(), x, y);
}

} // namespace ed
