#include "git/diff_view.hpp"

#include "app/editor_app.hpp"
#include "core/files.hpp"
#include "core/raven.hpp"
#include "core/ui_kit.hpp"
#include "editor/document_manager.hpp"
#include "git/diff_model.hpp"
#include "git/git.hpp"
#include "git/line_pane.hpp"

#include <algorithm>
#include <format>

namespace ed {

namespace dm = diffmodel;

namespace {

std::string expand_tabs(std::string_view text, int tab = 4) {
	if (!text.empty() && text.back() == '\r') text.remove_suffix(1);
	std::string out;
	out.reserve(text.size());
	int col = 0;
	for (char c : text) {
		if (c == '\t') {
			const int n = tab - col % tab;
			out.append(static_cast<size_t>(n), ' ');
			col += n;
		} else {
			out += c;
			if ((static_cast<unsigned char>(c) & 0xC0) != 0x80) ++col;
		}
	}
	return out;
}

// a new file as a diff that adds all of it (what `git diff` would show once it is tracked)
// the language name of a file ("TypeScript"), "" when none
std::string language_of(const std::string& path) {
	const char* language = Rlanguage_for_file(path.c_str());
	return language ? language : "";
}

// the file a header line of a diff names: "diff --git a/x b/y" -> y, "+++ b/y" -> y
std::string header_file(std::string_view line) {
	if (line.starts_with("+++ ")) {
		std::string_view p = line.substr(4);
		if (p == "/dev/null") return {};
		if (p.starts_with("b/")) p.remove_prefix(2);
		return std::string(p);
	}
	if (line.starts_with("diff --git ")) {
		const size_t b = line.rfind(" b/");
		if (b != std::string_view::npos) return std::string(line.substr(b + 3));
	}
	return {};
}

std::string untracked_diff(const std::string& path, const std::string& content) {
	int lines = 0;
	std::string body;
	size_t start = 0;
	while (start < content.size()) {
		size_t end = content.find('\n', start);
		const bool last = end == std::string::npos;
		if (last) end = content.size();
		body += "+" + content.substr(start, end - start) + "\n";
		if (last) body += "\\ No newline at end of file\n";
		++lines;
		start = end + 1;
	}
	return std::format("diff --git a/{0} b/{0}\nnew file mode 100644\n--- /dev/null\n+++ b/{0}\n@@ -0,0 +1,{1} @@\n{2}", path, lines, body);
}

} // namespace

// ---------------------------------------------------------------------------
//  A diff tab
// ---------------------------------------------------------------------------

class DiffView::Tab {
public:
	std::string key, path, title;
	bool staged = false, untracked = false, fixed_text = false; // fixed_text: a diff given as text (a commit)
	Rid root = R_INVALID_ID;
	Rid title_label = R_INVALID_ID, mode_label = R_INVALID_ID, added_label = R_INVALID_ID, removed_label = R_INVALID_ID;
	Rid hint = R_INVALID_ID, stage_button = R_INVALID_ID, unstage_button = R_INVALID_ID, discard_button = R_INVALID_ID;
	std::unique_ptr<LinePane> pane;
	dm::Diff diff;
	int generation = 0;

	void render(std::string_view text, bool keep_view);
	void update_chrome();
	int next_hunk(int step) const;
};

void DiffView::Tab::render(std::string_view text, bool keep_view) {
	diff = dm::parse(text);
	std::vector<LinePane::Row> rows;
	rows.reserve(diff.lines.size());
	// syntax colors: the language of the file each line belongs to (from the file headers)
	uint8_t lang = path.empty() ? 0 : pane->language_id(language_of(path));
	for (const dm::Line& l : diff.lines) {
		LinePane::Row row;
		row.old_no = l.old_no;
		row.new_no = l.new_no;
		row.tag = l.hunk;
		switch (l.kind) {
		case dm::LineKind::Header:
			row.text = expand_tabs(l.text);
			row.tint = LinePane::Tint::Header;
			if (const std::string file = header_file(l.text); !file.empty()) lang = pane->language_id(language_of(file));
			break;
		case dm::LineKind::Hunk:
			row.text = expand_tabs(l.text);
			row.tint = LinePane::Tint::Hunk;
			break;
		case dm::LineKind::NoNewline:
			row.text = expand_tabs(l.text);
			row.tint = LinePane::Tint::Muted;
			break;
		case dm::LineKind::Added:
		case dm::LineKind::Removed:
		case dm::LineKind::Context:
			row.text = expand_tabs(l.text.empty() ? std::string_view() : std::string_view(l.text).substr(1));
			row.lang = lang;
			if (l.kind == dm::LineKind::Added) {
				row.tint = LinePane::Tint::Added;
				row.sign = '+';
			} else if (l.kind == dm::LineKind::Removed) {
				row.tint = LinePane::Tint::Removed;
				row.sign = '-';
			}
			break;
		}
		rows.push_back(std::move(row));
	}
	// the words that changed: a run of removed lines followed by added ones, paired in order
	for (size_t i = 0; i < diff.lines.size();) {
		if (diff.lines[i].kind != dm::LineKind::Removed) {
			++i;
			continue;
		}
		const size_t removed = i;
		while (i < diff.lines.size() && diff.lines[i].kind == dm::LineKind::Removed) ++i;
		const size_t added = i;
		while (i < diff.lines.size() && diff.lines[i].kind == dm::LineKind::Added) ++i;
		const size_t pairs = std::min(added - removed, i - added);
		for (size_t k = 0; k < pairs; ++k) {
			LinePane::Row& a = rows[removed + k];
			LinePane::Row& b = rows[added + k];
			int af = 0, at = 0, bf = 0, bt = 0;
			if (!dm::changed_span(a.text, b.text, af, at, bf, bt)) continue;
			a.mark_from = af;
			a.mark_to = at;
			b.mark_from = bf;
			b.mark_to = bt;
		}
	}
	if (rows.empty()) {
		LinePane::Row row;
		row.text = "No changes.";
		row.tint = LinePane::Tint::Muted;
		rows.push_back(std::move(row));
	}
	pane->set_rows(std::move(rows), keep_view);
	if (!keep_view && !diff.hunks.empty()) {
		pane->set_cursor(diff.hunks.front().header + 1);
		pane->reveal(diff.hunks.front().header, 0.15f);
	}
	update_chrome();
}

void DiffView::Tab::update_chrome() {
	set_text(title_label, path.empty() ? title : path);
	set_text(mode_label, fixed_text ? "COMMIT" : untracked ? "UNTRACKED" : staged ? "STAGED" : "UNSTAGED");
	set_text(added_label, std::format("+{}", diff.added));
	set_text(removed_label, std::format("−{}", diff.removed));
	const bool lines = pane->has_range();
	set_visible(stage_button, !fixed_text && !staged);
	set_visible(unstage_button, !fixed_text && staged);
	set_visible(discard_button, !fixed_text && !staged && !untracked);
	Rbutton_set_text(stage_button, lines ? "Stage Lines" : "Stage Hunk");
	Rbutton_set_text(unstage_button, lines ? "Unstage Lines" : "Unstage Hunk");
	Rbutton_set_text(discard_button, lines ? "Discard Lines" : "Discard Hunk");
	const int hunk = dm::hunk_at(diff, pane->cursor());
	std::string text;
	if (hunk >= 0) text = std::format("hunk {}/{}", hunk + 1, diff.hunks.size());
	if (!fixed_text) text += staged ? "   U unstage" : untracked ? "   S stage" : "   S stage · X discard";
	set_text(hint, text);
}

int DiffView::Tab::next_hunk(int step) const {
	if (diff.hunks.empty()) return -1;
	const int current = dm::hunk_at(diff, pane->cursor());
	const int n = static_cast<int>(diff.hunks.size());
	int next = current < 0 ? 0 : current + step;
	// a cursor above the first hunk header: "next" is the first one
	if (current >= 0 && step > 0 && pane->cursor() < diff.hunks[static_cast<size_t>(current)].header) next = current;
	return std::clamp(next, 0, n - 1);
}

// ---------------------------------------------------------------------------
//  DiffView
// ---------------------------------------------------------------------------

DiffView::DiffView(EditorApp& app, Git& git) : app_(app), git_(git) {}

DiffView::~DiffView() = default;

void DiffView::init() {
	auto& c = app_.commands();
	auto has = [this] { return active() != nullptr; };
	auto act = [this](Action action, bool lines) {
		return [this, action, lines] {
			if (Tab* tab = active()) apply(*tab, action, lines);
		};
	};
	c.add("git.stage_hunk", "Git: Stage Hunk (or Selected Lines)", "", act(Action::Stage, false), has);
	c.add("git.unstage_hunk", "Git: Unstage Hunk (or Selected Lines)", "", act(Action::Unstage, false), has);
	c.add("git.discard_hunk", "Git: Discard Hunk (or Selected Lines)", "", act(Action::Discard, false), has);
	c.add("git.stage_lines", "Git: Stage Line(s)", "", act(Action::Stage, true), has);
	c.add("git.unstage_lines", "Git: Unstage Line(s)", "", act(Action::Unstage, true), has);
	c.add("git.discard_lines", "Git: Discard Line(s)", "", act(Action::Discard, true), has);
	c.add("git.diff_next_hunk", "Git: Next Hunk", "", [this] {
		if (Tab* tab = active(); tab && !tab->diff.hunks.empty()) {
			const int h = tab->next_hunk(1);
			tab->pane->set_cursor(tab->diff.hunks[static_cast<size_t>(h)].header + 1);
		}
	}, has);
	c.add("git.diff_prev_hunk", "Git: Previous Hunk", "", [this] {
		if (Tab* tab = active(); tab && !tab->diff.hunks.empty()) {
			const int h = tab->next_hunk(-1);
			tab->pane->set_cursor(tab->diff.hunks[static_cast<size_t>(h)].header + 1);
		}
	}, has);
	c.add("git.diff_open_file", "Git: Open File at Diff Line", "", [this] {
		Tab* tab = active();
		if (!tab || tab->path.empty() || tab->diff.lines.empty()) return;
		const auto& line = tab->diff.lines[static_cast<size_t>(std::min(tab->pane->cursor(), static_cast<int>(tab->diff.lines.size()) - 1))];
		int number = line.new_no ? line.new_no : line.old_no;
		if (number <= 0 && line.hunk >= 0) number = tab->diff.hunks[static_cast<size_t>(line.hunk)].new_start;
		app_.docs().open_at(git_.absolute(tab->path), TextPos{ std::max(0, number - 1), 0 });
	}, has);
	c.add("git.diff_reload", "Git: Refresh Diff", "", [this] {
		if (Tab* tab = active(); tab && !tab->fixed_text) open(tab->path, tab->staged, tab->untracked);
	}, has);
}

DiffView::Tab* DiffView::find(const std::string& key) const {
	for (const auto& tab : tabs_) {
		if (tab->key == key && Rwidget_is_valid(tab->root)) return tab.get();
	}
	return nullptr;
}

DiffView::Tab* DiffView::active() const {
	const DocumentManager& docs = app_.docs();
	for (const auto& tab : tabs_) {
		if (tab->pane->widget() != R_INVALID_ID && Rwidget_is_focused(tab->pane->widget())) return tab.get();
	}
	// the one in front: in the active pane first
	for (int pass = 0; pass < 2; ++pass) {
		for (int i = 0; i < DocumentManager::kPanes; ++i) {
			if ((pass == 0) != (i == docs.active_pane())) continue;
			const Rid tabs = docs.pane(i).tabs;
			const Rid front = Rtab_view_get_tab(tabs, Rtab_view_get_active(tabs));
			for (const auto& tab : tabs_) {
				if (tab->root == front) return tab.get();
			}
		}
	}
	return nullptr;
}

DiffView::Tab* DiffView::create(const std::string& key) {
	const std::string xml = files::generic(app_.ui_dir() / "panels" / "git_diff.xml");
	const Rid root = Rwidget_create_from_xml_file(xml.c_str());
	if (root == R_INVALID_ID) return nullptr;
	auto tab = std::make_unique<Tab>();
	tab->key = key;
	tab->root = root;
	tab->title_label = find_widget(root, "diff.title");
	tab->mode_label = find_widget(root, "diff.mode");
	tab->added_label = find_widget(root, "diff.added");
	tab->removed_label = find_widget(root, "diff.removed");
	tab->hint = find_widget(root, "diff.hint");
	tab->stage_button = find_widget(root, "diff.stage");
	tab->unstage_button = find_widget(root, "diff.unstage");
	tab->discard_button = find_widget(root, "diff.discard");
	const Rid font = app_.code_font() != R_INVALID_ID ? app_.code_font() : Rfont_get_monospace();
	tab->pane = std::make_unique<LinePane>(font, app_.config().font_size);
	const Rid body = find_widget(root, "diff.body");
	Rwidget_add_child(body, tab->pane->widget());
	Rslot_set_fill(tab->pane->widget(), 1.0f);

	Tab* self = tab.get();
	tab->pane->on_cursor = [self] { self->update_chrome(); };
	tab->pane->on_activate = [this](int) { app_.commands().run("git.diff_open_file"); };
	tab->pane->on_key = [this, self](const REvent& event) {
		if (event.modifiers & (R_MOD_CTRL | R_MOD_SUPER | R_MOD_ALT)) return false;
		const bool shift = (event.modifiers & R_MOD_SHIFT) != 0;
		switch (event.key) {
		case R_KEY_S: apply(*self, Action::Stage, shift); return true;
		case R_KEY_U: apply(*self, Action::Unstage, shift); return true;
		case R_KEY_X: apply(*self, Action::Discard, shift); return true;
		case R_KEY_N: app_.commands().run("git.diff_next_hunk"); return true;
		case R_KEY_P: app_.commands().run("git.diff_prev_hunk"); return true;
		case R_KEY_R: app_.commands().run("git.diff_reload"); return true;
		default: return false;
		}
	};
	// the tab was closed: drop it once the destroy callback has returned
	std::weak_ptr<bool> alive = alive_;
	tab->pane->on_destroyed = [this, self, alive] {
		post_ui([this, self, alive] {
			if (!alive.expired()) forget(self);
		});
	};

	const DocumentManager& docs = app_.docs();
	Rtab_view_add_tab(docs.pane(docs.active_pane()).tabs, "Diff", root);
	tabs_.push_back(std::move(tab));
	return self;
}

void DiffView::forget(Tab* tab) {
	std::erase_if(tabs_, [tab](const std::unique_ptr<Tab>& t) { return t.get() == tab; });
}

void DiffView::open(const std::string& path, bool staged, bool untracked) {
	const std::string key = path + (staged ? "\x1f" "staged" : "");
	Tab* tab = find(key);
	const bool fresh = tab == nullptr;
	if (!tab && !(tab = create(key))) return;
	tab->path = path;
	tab->staged = staged;
	tab->untracked = untracked;
	tab->fixed_text = false;
	tab->title = fs::path(path).filename().string() + (staged ? " (staged)" : "") + " Δ";
	for (int i = 0; i < DocumentManager::kPanes; ++i) {
		const Rid tabs = app_.docs().pane(i).tabs;
		if (Rtab_view_find_tab(tabs, tab->root) < 0) continue;
		Rtab_view_set_tab_title(tabs, tab->root, tab->title.c_str());
		Rtab_view_show_tab(tabs, tab->root);
	}
	Rwidget_focus(tab->pane->widget());
	load(*tab, !fresh);
}

void DiffView::load(Tab& tab, bool keep_view) {
	const int generation = ++tab.generation;
	std::weak_ptr<bool> alive = alive_;
	auto deliver = [this, key = tab.key, generation, keep_view, alive](std::string text) {
		if (alive.expired()) return;
		Tab* t = find(key);
		if (!t || t->generation != generation) return; // closed, or a newer load is on its way
		t->render(text, keep_view);
	};
	if (tab.untracked) {
		run_async([file = git_.absolute(tab.path), path = tab.path, deliver] {
			std::string content;
			std::string text = files::read(file, content) ? untracked_diff(path, content) : std::string();
			post_ui([deliver, text = std::move(text)] { deliver(text); });
		});
		return;
	}
	std::vector<std::string> args = { "diff", "--no-ext-diff" };
	if (tab.staged) args.push_back("--cached");
	args.insert(args.end(), { "--", tab.path });
	git_.run(std::move(args), [deliver](const ProcessResult& r) { deliver(r.out); });
}

void DiffView::show(const std::string& key, const std::string& title, std::string_view text) {
	Tab* tab = find(key);
	if (!tab && !(tab = create(key))) return;
	tab->path.clear();
	tab->title = title;
	tab->fixed_text = true;
	++tab->generation;
	for (int i = 0; i < DocumentManager::kPanes; ++i) {
		const Rid tabs = app_.docs().pane(i).tabs;
		if (Rtab_view_find_tab(tabs, tab->root) < 0) continue;
		Rtab_view_set_tab_title(tabs, tab->root, title.c_str());
		Rtab_view_show_tab(tabs, tab->root);
	}
	tab->render(text, false);
	Rwidget_focus(tab->pane->widget());
}

void DiffView::reload_all() {
	for (const auto& tab : tabs_) {
		if (!tab->fixed_text && Rwidget_is_valid(tab->root)) load(*tab, true);
	}
}

void DiffView::apply(Tab& tab, Action action, bool lines_only) {
	if (tab.fixed_text) {
		app_.status("This diff is read-only.");
		return;
	}
	if ((action == Action::Unstage) != tab.staged) {
		app_.status(tab.staged ? "These changes are staged: unstage them (U)." : "These changes are not staged: stage (S) or discard (X) them.");
		return;
	}
	if (action == Action::Discard && tab.untracked) {
		app_.status("Untracked file: discard it from Git Studio (X on the file).");
		return;
	}
	int from = 0, to = 0;
	tab.pane->selection(from, to);
	const bool whole = !lines_only && from == to;
	const bool reverse = action != Action::Stage;
	const std::string patch = dm::build_patch(tab.diff, from, to, reverse, whole);
	const char* what = action == Action::Stage ? "stage" : action == Action::Unstage ? "unstage" : "discard";
	if (patch.empty()) {
		app_.status("Nothing to {} here: put the cursor on a hunk or select changed lines.", what);
		return;
	}
	if (action == Action::Discard &&
		!confirm(app_.window(), "Discard changes", whole ? "Discard this hunk? This cannot be undone." : "Discard the selected lines? This cannot be undone.")) {
		return;
	}
	std::vector<std::string> args = { "apply", "--whitespace=nowarn" };
	if (action != Action::Discard) args.push_back("--cached");
	if (reverse) args.push_back("-R");
	args.push_back("-");
	const std::string scope = whole ? "hunk" : "lines";
	std::weak_ptr<bool> alive = alive_;
	git_.run(std::move(args), [this, alive, action, what, scope, tab = &tab](const ProcessResult& r) {
		if (alive.expired()) return;
		if (!r.started || r.exit_code != 0) {
			std::string error = r.err.empty() ? r.out : r.err;
			error = error.substr(0, error.find('\n'));
			app_.status("Cannot {} the {}: {}", what, scope, error.empty() ? std::string("git apply failed") : error);
			return;
		}
		app_.status("{} {}.", action == Action::Stage ? "Staged" : action == Action::Unstage ? "Unstaged" : "Discarded", scope);
		if (action == Action::Discard) app_.docs().reload_changed();
		// a new file staged (even in part) is tracked now: its worktree diff is a normal one
		if (action == Action::Stage) {
			for (const auto& t : tabs_) t->untracked = t->untracked && t.get() != tab;
		}
		git_.refresh();
		reload_all();
	}, patch);
}

} // namespace ed
