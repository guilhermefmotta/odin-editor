#include "workspace/workspace_review.hpp"

#include "app/editor_app.hpp"
#include "core/command_registry.hpp"
#include "core/files.hpp"
#include "core/raven.hpp"
#include "core/ui_kit.hpp"
#include "editor/document.hpp"
#include "editor/document_manager.hpp"
#include "git/diff_view.hpp"
#include "session/agent_view.hpp"
#include "session/changes_tree.hpp"
#include "session/session_model.hpp"
#include "session/sessions.hpp"
#include "team/team.hpp"
#include "workspace/workspace.hpp"
#include "workspace/workspace_changes.hpp"
#include "workspace/workspaces_panel.hpp"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdio>
#include <format>
#include <set>

namespace ed {

namespace dm = diffmodel;

namespace {

constexpr int kMaxRows = 1200;      // a file's diff rows shown before "Show all"
constexpr size_t kMaxCache = 400;   // diffs kept

const char* const kFold = "\xE2\x96\xBE";   // ▾
const char* const kUnfold = "\xE2\x96\xB8"; // ▸
const char* const kCheck = "\xE2\x9C\x93";  // ✓
const char* const kCircle = "\xE2\x97\x8B"; // ○
const char* const kDot = " \xC2\xB7 ";      // " · "
const char* const kMinus = "\xE2\x88\x92";  // −

std::string generic_path(const fs::path& p) { return wslist::normal(files::generic(p)); }

int count_lines(std::string_view text) {
	if (text.empty()) return 0;
	return static_cast<int>(std::count(text.begin(), text.end(), '\n')) + (text.back() == '\n' ? 0 : 1);
}

std::string plural(size_t n, const char* word) { return std::format("{} {}{}", n, word, n == 1 ? "" : "s"); }

} // namespace

WorkspaceReview::WorkspaceReview(EditorApp& app, WorkspaceChanges& changes) : app_(app), changes_(changes) {}

WorkspaceReview::~WorkspaceReview() {
	*alive_ = false;
	if (pane_) pane_->on_destroyed = nullptr;
}

void WorkspaceReview::init() {
	auto& c = app_.commands();
	c.add("workspace.review", "Workspace: Review Changes (every diff of this workspace, like a pull request)", "Mod+Alt+Shift+R", [this] { open(); });
	auto has = [this] { return is_open(); };
	c.add("workspace.review_send", "Review: Send Comments to the Bots", "", [this] { send_comments(); }, has);
	c.add("workspace.review_undo", "Review: Undo Revert", "", [this] { undo_revert(); }, has);
}

bool WorkspaceReview::is_open() const { return pane_ && root_ != R_INVALID_ID && Rwidget_is_valid(root_); }

// ---------------------------------------------------------------------------
//  The tab
// ---------------------------------------------------------------------------

bool WorkspaceReview::build() {
	if (is_open()) return true;
	root_ = Rwidget_create_from_xml_file(files::generic(app_.ui_dir() / "panels" / "workspace_review.xml").c_str());
	if (root_ == R_INVALID_ID) return false;
	title_ = find_widget(root_, "rv.title");
	progress_ = find_widget(root_, "rv.progress");
	bar_ = find_widget(root_, "rv.bar");
	filter_ = find_widget(root_, "rv.filter");
	who_ = find_widget(root_, "rv.who");
	summary_ = find_widget(root_, "rv.summary");
	file_label_ = find_widget(root_, "rv.file");
	expand_ = find_widget(root_, "rv.expand");
	send_ = find_widget(root_, "rv.send");
	undo_ = find_widget(root_, "rv.undo");
	revert_hunk_ = find_widget(root_, "rv.revert_hunk");
	revert_file_ = find_widget(root_, "rv.revert_file");
	comment_ = find_widget(root_, "rv.comment");

	const Rid font = app_.code_font() != R_INVALID_ID ? app_.code_font() : Rfont_get_monospace();
	pane_ = std::make_unique<LinePane>(font, std::max(10.0f, app_.config().font_size - 0.5f));
	pane_->set_action_column(true);
	Rwidget_add_child(find_widget(root_, "rv.body"), pane_->widget());
	Rslot_set_fill(pane_->widget(), 1.0f);
	pane_->on_scroll = [this] {
		load_visible();
		sync_list_to_view();
	};
	pane_->on_cursor = [this] {
		load_visible();
		sync_list_to_view();
		update_chrome();
	};
	pane_->on_activate = [this](int row) { open_at_row(row); };
	pane_->on_open = [this](int row, bool) { open_at_row(row); };
	pane_->on_context = [this](int row, float x, float y) { show_menu(row, x, y); };
	pane_->on_action = [this](int row, int action) {
		const int f = row >= 0 && row < static_cast<int>(refs_.size()) ? refs_[static_cast<size_t>(row)].file : -1;
		if (f < 0 || refs_[static_cast<size_t>(row)].kind != RowKind::File) return;
		if (action == 0) set_collapsed(f, !files_[static_cast<size_t>(f)].collapsed);
		else toggle_viewed(f);
	};
	pane_->on_key = [this](const REvent& e) {
		if (e.modifiers & (R_MOD_CTRL | R_MOD_SUPER | R_MOD_ALT)) return false;
		const bool shift = (e.modifiers & R_MOD_SHIFT) != 0;
		int file = -1;
		switch (e.key) {
		case R_KEY_J: step_file(1); return true;
		case R_KEY_K: step_file(-1); return true;
		case R_KEY_N: step_hunk(shift ? -1 : 1); return true;
		case R_KEY_P: step_hunk(-1); return true;
		case R_KEY_V:
			if ((file = file_at(pane_->cursor())) >= 0) toggle_viewed(file);
			return true;
		case R_KEY_C: comment(std::nullopt); return true;
		case R_KEY_O:
		case R_KEY_SPACE:
			if ((file = file_at(pane_->cursor())) >= 0) set_collapsed(file, !files_[static_cast<size_t>(file)].collapsed);
			return true;
		default: return false;
		}
	};
	std::weak_ptr<bool> alive = alive_;
	pane_->on_destroyed = [this, alive] {
		post_ui([this, alive] {
			if (const auto a = alive.lock(); a && *a) forget_tab();
		});
	};

	tree_ = std::make_unique<session::ChangesTree>(app_, find_widget(root_, "rv.tree"));
	auto index_of = [this](const std::string& path) {
		for (size_t i = 0; i < files_.size(); ++i)
			if (files_[i].entry.path == path) return static_cast<int>(i);
		return -1;
	};
	tree_->on_select = [this, index_of] {
		if (syncing_) return;
		const auto sel = tree_->selection();
		if (sel.empty() || sel.front().kind != session::ChangesTree::Target::Kind::File || sel.front().files.empty()) return;
		const int f = index_of(sel.front().files.front()->id);
		if (f >= 0 && f != file_at(pane_->cursor())) go_to_file(f, false);
	};
	tree_->on_open = [this, index_of](const session::ChangesTree::Target& t) {
		if (t.files.empty()) return;
		const int f = index_of(t.files.front()->id);
		if (f >= 0 && header_row(f) >= 0) open_at_row(header_row(f));
	};
	tree_->on_review = [this, index_of](const session::ChangesTree::Target& t, bool reviewed) {
		for (const auto* file : t.files) {
			const int f = index_of(file->id);
			if (f >= 0 && files_[static_cast<size_t>(f)].viewed != reviewed) toggle_viewed(f);
		}
	};
	tree_->on_menu = [this, index_of](const session::ChangesTree::Target& t, Rid menu) {
		if (t.kind != session::ChangesTree::Target::Kind::File || t.files.empty()) return;
		const int f = index_of(t.files.front()->id);
		if (f < 0) return;
		static WorkspaceReview* self = nullptr;
		static int target = -1;
		self = this;
		target = f;
		auto add = [&](const char* text, RMenuItemClickedCallback cb) { Rmenu_item_set_clicked_callback(Rmenu_add_item(menu, text), cb, this); };
		add(files_[static_cast<size_t>(f)].viewed ? "Mark Not Viewed" : "Mark Viewed", [](Rid, void*) { post_ui([] { self->toggle_viewed(target); }); });
		add("Open File", [](Rid, void*) { post_ui([] { if (self->header_row(target) >= 0) self->open_at_row(self->header_row(target)); }); });
		Rmenu_add_separator(menu);
		add("Revert File\xE2\x80\xA6", [](Rid, void*) { post_ui([] { self->revert_file(target, false); }); });
		add("Not This Workspace's (Forget)", [](Rid, void*) {
			post_ui([] {
				if (target >= 0 && target < static_cast<int>(self->files_.size())) self->changes_.forget({ fs::path(self->files_[static_cast<size_t>(target)].entry.path) });
			});
		});
	};

	Rtext_input_set_changed_callback(filter_, [](Rid, const char* text, void* u) {
		auto* self = static_cast<WorkspaceReview*>(u);
		self->filter_state_.text = text ? text : "";
		self->render();
		self->update_list();
	}, this);
	Rcombo_box_set_changed_callback(who_, [](Rid, int index, void* u) {
		auto* self = static_cast<WorkspaceReview*>(u);
		using wsreview::Who;
		static const Who fixed[] = { Who::All, Who::Bots, Who::Commands, Who::Me };
		if (index >= 0 && index < 4) {
			self->filter_state_.who = fixed[index];
			self->filter_state_.session.clear();
		} else if (index >= 4 && static_cast<size_t>(index - 4) < self->who_sessions_.size()) {
			self->filter_state_.who = Who::Session;
			self->filter_state_.session = self->who_sessions_[static_cast<size_t>(index - 4)];
		}
		self->render();
		self->update_list();
	}, this);
	auto click = [](Rid button, void (*fn)(WorkspaceReview*), WorkspaceReview* self) {
		struct Thunk {
			void (*fn)(WorkspaceReview*);
			WorkspaceReview* self;
		};
		// one per button, alive as long as the review
		static std::vector<std::unique_ptr<Thunk>> thunks;
		thunks.push_back(std::make_unique<Thunk>(Thunk{ fn, self }));
		Rbutton_set_clicked_callback(button, [](Rid, void* u) {
			auto* t = static_cast<Thunk*>(u);
			t->fn(t->self);
		}, thunks.back().get());
	};
	click(comment_, [](WorkspaceReview* s) { s->comment(std::nullopt); }, this);
	click(send_, [](WorkspaceReview* s) { s->send_comments(); }, this);
	click(undo_, [](WorkspaceReview* s) { s->undo_revert(); }, this);
	click(revert_hunk_, [](WorkspaceReview* s) {
		int f = -1;
		const int h = s->hunk_at_cursor(f);
		if (h < 0) return s->app_.status("Put the cursor on a hunk to revert it.");
		s->revert_hunk(f, h);
	}, this);
	click(revert_file_, [](WorkspaceReview* s) {
		const int f = s->file_at(s->pane_->cursor());
		if (f < 0) return s->app_.status("Put the cursor on a file to revert it.");
		s->revert_file(f, false);
	}, this);
	click(expand_, [](WorkspaceReview* s) {
		const std::vector<int> list = s->shown();
		const bool any_open = std::any_of(list.begin(), list.end(), [s](int i) { return !s->files_[static_cast<size_t>(i)].collapsed; });
		for (int i : list) s->files_[static_cast<size_t>(i)].collapsed = any_open;
		s->render();
		s->load_visible();
		s->update_chrome();
	}, this);

	const DocumentManager& docs = app_.docs();
	Rtab_view_add_tab(docs.pane(docs.active_pane()).tabs, "Review", root_);
	return true;
}

void WorkspaceReview::forget_tab() {
	if (menu_ != R_INVALID_ID && Rwidget_is_valid(menu_)) Rwidget_destroy(menu_);
	menu_ = R_INVALID_ID;
	tree_.reset();
	pane_.reset();
	root_ = R_INVALID_ID;
	refs_.clear();
	header_rows_.clear();
	++generation_;
	++load_generation_;
}

void WorkspaceReview::open(const std::string& path) {
	if (!app_.workspaces().ready() || app_.workspaces().active_id().empty()) return app_.status("No workspace yet.");
	if (!build()) return app_.status("The review could not be made.");
	const std::string title = "Review \xC2\xB7 " + app_.workspaces().name();
	for (int i = 0; i < DocumentManager::kPanes; ++i) {
		const Rid tabs = app_.docs().pane(i).tabs;
		if (Rtab_view_find_tab(tabs, root_) < 0) continue;
		Rtab_view_set_tab_title(tabs, root_, title.c_str());
		Rtab_view_show_tab(tabs, root_);
	}
	Rwidget_focus(pane_->widget());
	collect(path);
}

void WorkspaceReview::refresh() {
	if (is_open()) collect();
}

// ---------------------------------------------------------------------------
//  The files: counts and stamps on a worker
// ---------------------------------------------------------------------------

void WorkspaceReview::collect(const std::string& focus) {
	const std::string ws = app_.workspaces().active_id();
	if (ws != workspace_) {
		files_.clear();
		comments_.clear();
		stash_.clear();
		filter_state_ = {};
	}
	workspace_ = ws;
	const wsledger::Ledger ledger = changes_.ledger(ws);
	std::vector<std::string> roots;
	for (const WorkspaceRoot& r : app_.workspace().roots().list()) roots.push_back(generic_path(r.path));
	const int generation = ++generation_;
	std::weak_ptr<bool> alive = alive_;
	WorkspaceChanges* changes = &changes_;
	run_async([this, alive, generation, ws, ledger, roots, changes, focus] {
		auto out = std::make_shared<std::vector<File>>();
		for (const wsledger::Entry& e : ledger.files) {
			File f;
			f.entry = e;
			f.place = wsreview::place_of(e.path, roots);
			const fs::path p(e.path);
			bool big = false;
			const std::optional<std::string> now = wsfiles::read_small(p, &big);
			uintmax_t size = 0;
			const int64_t t = wsfiles::mtime_ms(p, &size);
			f.exists = now.has_value();
			f.stamp = wsledger::stamp_of(f.exists, now && !big ? wsledger::hash_text(*now) : std::string(), big ? t : 0, size);
			f.key = std::format("{}|{}|{}|{}", e.blob, t, size, f.exists ? 1 : 0);
			if (e.base == wsledger::Base::Absent) {
				if (!f.exists) continue; // made and deleted again: nothing to review (it leaves the ledger)
				f.state = 'A';
				f.added = big ? 0 : count_lines(*now);
			} else if (e.base == wsledger::Base::Blob) {
				const std::optional<std::string> before = changes->baseline(ws, e.blob);
				if (!before) f.state = '?';
				else if (!f.exists) {
					f.state = 'D';
					f.removed = count_lines(*before);
				} else if (big) {
					f.state = '?';
				} else {
					f.state = 'M';
					wsfiles::unified(before, now, "f", &f.added, &f.removed);
				}
			} else {
				f.state = f.exists ? '?' : 'D';
			}
			out->push_back(std::move(f));
		}
		std::stable_sort(out->begin(), out->end(), [](const File& a, const File& b) {
			if (a.place.service != b.place.service) return a.place.service < b.place.service;
			return a.place.rel < b.place.rel;
		});
		post_ui([this, alive, generation, out, focus] {
			if (const auto a = alive.lock(); !a || !*a) return;
			if (generation != generation_ || !is_open()) return;
			std::map<std::string, const File*> before;
			for (const File& f : files_) before[f.entry.path] = &f;
			std::vector<File> next = std::move(*out);
			for (File& f : next) {
				f.viewed = wsledger::is_viewed(f.entry, f.stamp);
				const auto it = before.find(f.entry.path);
				if (it != before.end()) {
					f.collapsed = it->second->collapsed;
					f.show_all = it->second->show_all;
					if (it->second->key == f.key) f.diffed = it->second->diffed;
					// marked viewed (folded) or changed again (open again)
					if (it->second->viewed != f.viewed) f.collapsed = f.viewed;
				} else {
					f.collapsed = f.viewed;
				}
				if (!f.diffed) {
					const auto c = cache_.find(f.entry.path + "\x1f" + f.key);
					if (c != cache_.end()) f.diffed = c->second;
				}
			}
			files_ = std::move(next);
			fill_who();
			render();
			update_list();
			if (!focus.empty()) {
				for (size_t i = 0; i < files_.size(); ++i)
					if (files_[i].entry.path == focus) go_to_file(static_cast<int>(i));
			}
			load_visible();
			update_chrome();
			std::fprintf(stderr, "[test] review: %zu file(s), %zu row(s)\n", files_.size(), refs_.size());
		});
	});
}

std::vector<int> WorkspaceReview::shown() const {
	std::vector<int> out;
	for (size_t i = 0; i < files_.size(); ++i)
		if (wsreview::matches(files_[i].entry, files_[i].place.rel, filter_state_)) out.push_back(static_cast<int>(i));
	return out;
}

int WorkspaceReview::file_at(int row) const {
	if (row < 0 || row >= static_cast<int>(refs_.size())) return -1;
	return refs_[static_cast<size_t>(row)].file;
}

int WorkspaceReview::header_row(int file) const {
	if (file < 0 || file >= static_cast<int>(header_rows_.size())) return -1;
	return header_rows_[static_cast<size_t>(file)];
}

// ---------------------------------------------------------------------------
//  The stacked diffs
// ---------------------------------------------------------------------------

void WorkspaceReview::render() {
	if (!is_open()) return;
	// where the view is: a file and the row in it (rows above may grow as their diffs come)
	auto anchor_of = [this](int row, int& file, int& offset) {
		file = file_at(row);
		offset = file >= 0 ? row - header_row(file) : 0;
	};
	int top_file = -1, top_offset = 0, cursor_file = -1, cursor_offset = 0;
	const float top = pane_->top();
	const float top_fraction = top - std::floor(top);
	anchor_of(static_cast<int>(top), top_file, top_offset);
	anchor_of(pane_->cursor(), cursor_file, cursor_offset);
	const bool cursor_was_shown = cursor_file >= 0;

	std::vector<LinePane::Row> rows;
	refs_.clear();
	header_rows_.assign(files_.size(), -1);
	auto push = [&](LinePane::Row row, Ref ref) {
		rows.push_back(std::move(row));
		refs_.push_back(ref);
	};
	auto info = [&](int file, const std::string& text, RowKind kind = RowKind::Info) {
		LinePane::Row r;
		r.text = text;
		r.tint = LinePane::Tint::Muted;
		push(std::move(r), Ref{ file, -1, kind, -1 });
	};
	for (int i : shown()) {
		File& f = files_[static_cast<size_t>(i)];
		header_rows_[static_cast<size_t>(i)] = static_cast<int>(rows.size());
		size_t notes = 0;
		for (const wsreview::Comment& c : comments_) notes += c.path == f.entry.path ? 1 : 0;
		LinePane::Row h;
		h.tint = LinePane::Tint::File;
		h.actions = std::string(f.collapsed ? kUnfold : kFold) + (f.viewed ? kCheck : kCircle);
		std::string text = f.place.rel;
		text += "   ";
		if (f.state == 'A') text += "new file  ";
		else if (f.state == 'D') text += "deleted  ";
		else if (f.state == '?') text += "changed, no baseline  ";
		if (f.entry.base == wsledger::Base::None && f.state == 'D') text += "(no baseline)  ";
		else if (f.state != '?') text += std::format("+{} {}{}", f.added, kMinus, f.removed);
		if (!f.entry.session.empty()) text += kDot + bot_name(f.entry.session);
		else if (f.entry.origin == wsledger::Origin::Editor || f.entry.origin == wsledger::Origin::Claimed) text += std::string(kDot) + "edited by you";
		if (f.entry.origin == wsledger::Origin::Command) text += " (command)";
		if (notes) text += kDot + plural(notes, "comment");
		if (f.viewed) text += std::string(kDot) + "Viewed";
		h.text = std::move(text);
		push(std::move(h), Ref{ i, -1, RowKind::File, -1 });
		if (!f.collapsed) {
			if (f.state == '?' || f.entry.base == wsledger::Base::None) {
				if (!f.exists) info(i, "  Deleted where no baseline could be kept (a command outside git): nothing to show or bring back.");
				else info(i, f.entry.binary ? "  Binary or too big: no baseline was kept, so no diff. Enter opens the file."
									   : "  Changed where no baseline could be kept (a command outside git), so no diff. Enter opens the file.");
			} else if (!f.diffed) {
				info(i, "  Loading the diff\xE2\x80\xA6");
			} else if (!f.diffed->note.empty()) {
				info(i, "  " + f.diffed->note);
			} else {
				const dm::Diff& diff = f.diffed->diff;
				std::vector<LinePane::Row> lines = diff_rows(diff, f.place.rel, *pane_);
				// the comments of this file, under the line they end on (found again by its number)
				std::map<int, std::vector<int>> under;
				for (size_t k = 0; k < comments_.size(); ++k) {
					const wsreview::Comment& c = comments_[k];
					if (c.path != f.entry.path) continue;
					int at = -1;
					for (size_t l = 0; l < diff.lines.size() && at < 0; ++l) {
						const dm::Line& dl = diff.lines[l];
						if ((c.to > 0 && dl.new_no == c.to) || (c.to == 0 && c.old_to > 0 && dl.old_no == c.old_to && dl.new_no == 0)) at = static_cast<int>(l);
					}
					if (at < 0) at = static_cast<int>(diff.lines.size()) - 1;
					under[at].push_back(static_cast<int>(k));
				}
				const int limit = f.show_all ? INT_MAX : kMaxRows;
				int emitted = 0;
				for (size_t k = 0; k < lines.size(); ++k) {
					if (lines[k].tint == LinePane::Tint::Header) continue;
					if (emitted >= limit) {
						info(i, std::format("  \xE2\x80\xA6 {} more lines \xC2\xB7 Show all (Enter)", lines.size() - k), RowKind::More);
						break;
					}
					push(std::move(lines[k]), Ref{ i, static_cast<int>(k), RowKind::Line, -1 });
					++emitted;
					if (const auto u = under.find(static_cast<int>(k)); u != under.end()) {
						for (int ci : u->second) {
							const std::string& body = comments_[static_cast<size_t>(ci)].text;
							size_t pos = 0;
							bool first = true;
							do {
								size_t end = body.find('\n', pos);
								if (end == std::string::npos) end = body.size();
								LinePane::Row note;
								note.tint = LinePane::Tint::Note;
								note.text = (first ? "  \xE2\x9C\x8E " : "    ") + body.substr(pos, end - pos); // ✎
								push(std::move(note), Ref{ i, -1, RowKind::Note, ci });
								first = false;
								pos = end + 1;
							} while (pos < body.size());
						}
					}
				}
				if (lines.empty()) info(i, "  No difference with its baseline.");
			}
		}
		LinePane::Row gap;
		push(std::move(gap), Ref{ i, -1, RowKind::Gap, -1 });
	}
	if (rows.empty()) {
		LinePane::Row r;
		r.tint = LinePane::Tint::Muted;
		r.text = files_.empty() ? "No change made by this workspace yet." : "No file matches the filters.";
		push(std::move(r), Ref{});
	}
	pane_->set_rows(std::move(rows), true);
	const int last = static_cast<int>(refs_.size()) - 1;
	if (cursor_was_shown && header_row(cursor_file) >= 0) {
		pane_->set_cursor(std::clamp(header_row(cursor_file) + cursor_offset, 0, last));
	}
	if (top_file >= 0 && header_row(top_file) >= 0) pane_->set_top(static_cast<float>(std::clamp(header_row(top_file) + top_offset, 0, last)) + top_fraction);
}

void WorkspaceReview::load_visible() {
	if (!is_open() || refs_.empty()) return;
	float x = 0, y = 0, w = 0, h = 0;
	Rwidget_get_rect(pane_->widget(), &x, &y, &w, &h);
	const int top = static_cast<int>(pane_->top());
	const int visible = h > 0 ? static_cast<int>(h / std::max(1.0f, pane_->line_height())) + 1 : 60;
	const int first = std::max(0, top - 4);
	const int last = std::min(static_cast<int>(refs_.size()), top + visible + 30);
	struct Job {
		std::string path, key, rel;
		wsledger::Entry entry;
	};
	auto jobs = std::make_shared<std::vector<Job>>();
	bool rerender = false;
	std::set<int> seen;
	for (int r = first; r < last; ++r) {
		const int i = refs_[static_cast<size_t>(r)].file;
		if (i < 0 || !seen.insert(i).second) continue;
		File& f = files_[static_cast<size_t>(i)];
		if (f.collapsed || f.state == '?' || f.entry.base == wsledger::Base::None || f.diffed || f.loading) continue;
		const auto c = cache_.find(f.entry.path + "\x1f" + f.key);
		if (c != cache_.end()) {
			f.diffed = c->second;
			rerender = true;
			continue;
		}
		f.loading = true;
		jobs->push_back({ f.entry.path, f.key, f.place.rel, f.entry });
	}
	if (rerender) render();
	if (jobs->empty()) return;
	const std::string ws = workspace_;
	const int generation = load_generation_;
	std::weak_ptr<bool> alive = alive_;
	WorkspaceChanges* changes = &changes_;
	run_async([this, alive, jobs, ws, generation, changes] {
		auto done = std::make_shared<std::vector<std::pair<Job, std::shared_ptr<const Diffed>>>>();
		for (const Job& j : *jobs) {
			auto d = std::make_shared<Diffed>();
			bool big = false;
			const std::optional<std::string> now = wsfiles::read_small(fs::path(j.path), &big);
			std::optional<std::string> before;
			if (j.entry.base == wsledger::Base::Blob) before = changes->baseline(ws, j.entry.blob);
			if (big) d->note = "Too big to show its diff. Enter opens the file.";
			else {
				const std::string text = wsfiles::unified(before, now, j.rel);
				if (text.empty()) d->note = "No difference with its baseline.";
				else d->diff = dm::parse(text);
			}
			done->emplace_back(j, std::move(d));
		}
		post_ui([this, alive, done, generation] {
			if (const auto a = alive.lock(); !a || !*a) return;
			if (generation != load_generation_ || !is_open()) return;
			if (cache_.size() > kMaxCache) cache_.clear();
			for (auto& [job, diffed] : *done) {
				cache_[job.path + "\x1f" + job.key] = diffed;
				for (File& f : files_) {
					if (f.entry.path != job.path) continue;
					f.loading = false;
					if (f.key == job.key) f.diffed = diffed;
				}
			}
			render();
			load_visible();
			update_chrome();
		});
	});
}

// ---------------------------------------------------------------------------
//  The list, the bar above the diffs
// ---------------------------------------------------------------------------

void WorkspaceReview::update_list() {
	if (!is_open() || !tree_) return;
	std::vector<session::ChangesTree::Group> groups;
	std::vector<session::ChangesTree::File> list;
	std::map<std::string, bool> group_seen;
	for (int i : shown()) {
		const File& f = files_[static_cast<size_t>(i)];
		if (!group_seen.count(f.place.service)) {
			group_seen[f.place.service] = true;
			groups.push_back({ f.place.service, f.place.service, f.place.root, static_cast<int>(groups.size()) });
		}
		session::ChangesTree::File t;
		t.group = f.place.service;
		t.rel = f.place.rel;
		if (t.rel.starts_with(f.place.service + "/")) t.rel = t.rel.substr(f.place.service.size() + 1);
		t.id = f.entry.path;
		t.added = f.added;
		t.removed = f.removed;
		t.state = f.state;
		t.reviewed = f.viewed;
		size_t notes = 0;
		for (const wsreview::Comment& c : comments_) notes += c.path == f.entry.path ? 1 : 0;
		if (notes) {
			t.hint = plural(notes, "comment");
			t.flagged = true;
			t.note = std::format("{} to send", plural(notes, "comment"));
		} else if (f.state == '?') {
			t.hint = "no baseline";
		}
		if (t.note.empty()) t.note = f.entry.session.empty() ? std::string("edited by you") : "changed by " + bot_name(f.entry.session);
		list.push_back(std::move(t));
	}
	tree_->set(std::move(groups), std::move(list));
	size_t viewed = 0;
	for (const File& f : files_) viewed += f.viewed ? 1 : 0;
	set_text(progress_, wsreview::progress(viewed, files_.size()));
	Rprogress_bar_set_value(bar_, files_.empty() ? 0.0f : static_cast<float>(viewed) / static_cast<float>(files_.size()));
	set_text(title_, app_.workspaces().name());
	const size_t n = shown().size();
	std::string summary = files_.empty() ? std::string("Nothing to review: this workspace changed no file yet.")
										 : std::format("{} changed{}", plural(files_.size(), "file"), n != files_.size() ? std::format(", {} shown", n) : std::string());
	if (!comments_.empty()) summary += kDot + std::format("{} pending", plural(comments_.size(), "comment"));
	set_text(summary_, summary);
	sync_list_to_view();
}

void WorkspaceReview::update_chrome() {
	if (!is_open()) return;
	const int f = file_at(pane_->cursor());
	if (f >= 0) {
		const File& file = files_[static_cast<size_t>(f)];
		int hf = -1;
		const int hunk = hunk_at_cursor(hf);
		std::string text = file.place.rel;
		if (hunk >= 0 && file.diffed) text += std::format("   hunk {}/{}", hunk + 1, file.diffed->diff.hunks.size());
		set_text(file_label_, text);
	} else {
		set_text(file_label_, "");
	}
	int hf = -1;
	Rwidget_set_enabled(revert_hunk_, hunk_at_cursor(hf) >= 0 ? R_TRUE : R_FALSE);
	Rwidget_set_enabled(revert_file_, f >= 0 && files_[static_cast<size_t>(f)].state != '?' && files_[static_cast<size_t>(f)].entry.base != wsledger::Base::None ? R_TRUE : R_FALSE);
	Rwidget_set_enabled(undo_, stash_.empty() ? R_FALSE : R_TRUE);
	Rwidget_set_enabled(send_, comments_.empty() ? R_FALSE : R_TRUE);
	std::string send = "Send Comments";
	if (!comments_.empty()) {
		const auto groups = wsreview::by_session(comments_, front_session());
		send = groups.size() == 1 ? std::format("Send {} to {}", plural(comments_.size(), "Comment"), bot_name(groups.front().first))
								  : std::format("Send {} to {} Bots", plural(comments_.size(), "Comment"), groups.size());
	}
	Rbutton_set_text(send_, send.c_str());
	const std::vector<int> list = shown();
	const bool any_open = std::any_of(list.begin(), list.end(), [this](int i) { return !files_[static_cast<size_t>(i)].collapsed; });
	Rbutton_set_text(expand_, any_open ? "Collapse All" : "Expand All");
}

void WorkspaceReview::sync_list_to_view() {
	if (!is_open() || !tree_) return;
	// the cursor's file when it is in view, else the file at the top
	int f = file_at(pane_->cursor());
	const int top = static_cast<int>(pane_->top());
	float x = 0, y = 0, w = 0, h = 0;
	Rwidget_get_rect(pane_->widget(), &x, &y, &w, &h);
	const int bottom = top + static_cast<int>(h / std::max(1.0f, pane_->line_height()));
	if (pane_->cursor() < top || pane_->cursor() > bottom) f = file_at(top);
	if (f < 0) return;
	syncing_ = true;
	tree_->select_ids({ files_[static_cast<size_t>(f)].place.service + "\x1f" + files_[static_cast<size_t>(f)].entry.path });
	syncing_ = false;
}

void WorkspaceReview::fill_who() {
	std::vector<std::string> sessions;
	for (const File& f : files_)
		if (!f.entry.session.empty() && std::find(sessions.begin(), sessions.end(), f.entry.session) == sessions.end()) sessions.push_back(f.entry.session);
	if (sessions == who_sessions_ && Rcombo_box_get_item_count(who_) > 0) return;
	who_sessions_ = sessions;
	Rcombo_box_clear_items(who_);
	for (const char* t : { "All changes", "Changed by bots", "Changed by commands", "Edited by me" }) Rcombo_box_add_item(who_, t);
	for (const std::string& key : who_sessions_) {
		std::string title = app_.sessions().session_title(key);
		if (title.size() > 40) title = title.substr(0, 39) + "\xE2\x80\xA6";
		const std::string item = bot_name(key) + (title.empty() ? std::string() : kDot + title);
		Rcombo_box_add_item(who_, item.c_str());
	}
	int selected = 0;
	using wsreview::Who;
	switch (filter_state_.who) {
	case Who::All: selected = 0; break;
	case Who::Bots: selected = 1; break;
	case Who::Commands: selected = 2; break;
	case Who::Me: selected = 3; break;
	case Who::Session: {
		const auto it = std::find(who_sessions_.begin(), who_sessions_.end(), filter_state_.session);
		selected = it == who_sessions_.end() ? 0 : 4 + static_cast<int>(it - who_sessions_.begin());
		if (it == who_sessions_.end()) filter_state_ = { Who::All, {}, filter_state_.text };
		break;
	}
	}
	Rcombo_box_set_selected(who_, selected);
}

std::string WorkspaceReview::bot_name(const std::string& key) const {
	const session::SessionRecord* r = app_.sessions().find_record(key);
	if (!r) return "a bot";
	if (const team::Teammate* t = app_.team().find(r->agent.empty() ? std::string("maestro") : r->agent); t && !t->name.empty()) return t->name;
	return r->agent.empty() ? std::string("Maestro") : r->agent;
}

std::string WorkspaceReview::front_session() const {
	Sessions& s = app_.sessions();
	std::string front;
	const std::vector<std::string> keys = s.shown_sessions(front);
	if (!front.empty()) return front;
	if (!keys.empty()) return keys.front();
	return s.front_session();
}

// ---------------------------------------------------------------------------
//  Moving around
// ---------------------------------------------------------------------------

void WorkspaceReview::go_to_file(int file, bool select_in_list) {
	const int row = header_row(file);
	if (row < 0) return;
	pane_->set_cursor(row);
	pane_->reveal(row, 0.0f);
	load_visible();
	if (select_in_list) sync_list_to_view();
	update_chrome();
}

void WorkspaceReview::step_file(int step) {
	const std::vector<int> list = shown();
	if (list.empty()) return;
	const int current = file_at(pane_->cursor());
	auto it = std::find(list.begin(), list.end(), current);
	int pos = it == list.end() ? (step > 0 ? -1 : static_cast<int>(list.size())) : static_cast<int>(it - list.begin());
	// on a file's lines, "previous" is its own bar first
	if (step < 0 && it != list.end() && pane_->cursor() > header_row(current)) pos += 1;
	pos = std::clamp(pos + step, 0, static_cast<int>(list.size()) - 1);
	go_to_file(list[static_cast<size_t>(pos)]);
}

void WorkspaceReview::step_hunk(int step) {
	const auto& rows = pane_->rows();
	const int n = static_cast<int>(rows.size());
	for (int r = pane_->cursor() + step; r >= 0 && r < n; r += step) {
		if (rows[static_cast<size_t>(r)].tint != LinePane::Tint::Hunk) continue;
		const int target = std::min(n - 1, r + 1);
		pane_->set_cursor(target);
		pane_->reveal(r, 0.2f);
		load_visible();
		update_chrome();
		return;
	}
	// past the last hunk in view: the next file's (its diff may not have come yet)
	if (step > 0) step_file(1);
}

void WorkspaceReview::set_collapsed(int file, bool collapsed) {
	if (file < 0 || file >= static_cast<int>(files_.size())) return;
	files_[static_cast<size_t>(file)].collapsed = collapsed;
	const int row = header_row(file);
	render();
	if (row >= 0 && header_row(file) >= 0) pane_->set_cursor(header_row(file));
	load_visible();
	update_chrome();
}

void WorkspaceReview::toggle_viewed(int file) {
	if (file < 0 || file >= static_cast<int>(files_.size())) return;
	File& f = files_[static_cast<size_t>(file)];
	f.viewed = !f.viewed;
	f.collapsed = f.viewed; // a file viewed folds (GitHub's way), unviewed opens again
	changes_.set_viewed(workspace_, f.entry.path, f.stamp, f.viewed);
	if (f.viewed) {
		f.entry.viewed = f.stamp;
		f.entry.viewed_at = std::max(f.entry.last, f.entry.viewed_at);
	} else {
		f.entry.viewed.clear();
	}
	std::fprintf(stderr, "[test] review: %s %s\n", f.viewed ? "viewed" : "not viewed", f.place.rel.c_str());
	render();
	if (header_row(file) >= 0) pane_->set_cursor(header_row(file));
	update_list();
	load_visible();
	update_chrome();
}

void WorkspaceReview::open_at_row(int row) {
	if (row < 0 || row >= static_cast<int>(refs_.size())) return;
	const Ref ref = refs_[static_cast<size_t>(row)];
	if (ref.file < 0) return;
	File& f = files_[static_cast<size_t>(ref.file)];
	if (ref.kind == RowKind::More) {
		f.show_all = true;
		render();
		return;
	}
	if (!f.exists) return app_.status("{} was deleted: revert it to bring it back.", f.place.rel);
	int line = 0;
	if (f.diffed && !f.diffed->diff.lines.empty()) {
		const auto& lines = f.diffed->diff.lines;
		int at = ref.kind == RowKind::Line ? ref.line : -1;
		if (at < 0 && !f.diffed->diff.hunks.empty()) at = f.diffed->diff.hunks.front().header + 1;
		if (at >= 0 && at < static_cast<int>(lines.size())) {
			// the new side's line; a removed line: the nearest new one of its hunk
			line = -1;
			for (int k = at; k < static_cast<int>(lines.size()) && line < 0 && lines[static_cast<size_t>(k)].hunk == lines[static_cast<size_t>(at)].hunk; ++k)
				if (lines[static_cast<size_t>(k)].new_no > 0) line = lines[static_cast<size_t>(k)].new_no - 1;
			const int h = lines[static_cast<size_t>(at)].hunk;
			if (line < 0 && h >= 0) line = std::max(0, f.diffed->diff.hunks[static_cast<size_t>(h)].new_start - 1);
			line = std::max(0, line);
		}
	}
	app_.docs().open_at(fs::path(f.entry.path), TextPos{ line, 0 });
}

int WorkspaceReview::hunk_at_cursor(int& file) const {
	file = -1;
	if (!pane_) return -1;
	const int row = pane_->cursor();
	if (row < 0 || row >= static_cast<int>(refs_.size())) return -1;
	const Ref& ref = refs_[static_cast<size_t>(row)];
	if (ref.kind != RowKind::Line || ref.file < 0) return -1;
	const File& f = files_[static_cast<size_t>(ref.file)];
	if (!f.diffed || ref.line < 0 || ref.line >= static_cast<int>(f.diffed->diff.lines.size())) return -1;
	file = ref.file;
	return f.diffed->diff.lines[static_cast<size_t>(ref.line)].hunk;
}

void WorkspaceReview::on_menu_item(Rid item, void* user_data) {
	auto* self = static_cast<WorkspaceReview*>(user_data);
	const auto index = reinterpret_cast<uintptr_t>(Rwidget_get_user_handle(item));
	if (index == 0 || index > self->menu_actions_.size()) return;
	auto action = self->menu_actions_[index - 1];
	std::weak_ptr<bool> alive = self->alive_;
	post_ui([action, alive] {
		if (const auto a = alive.lock(); a && *a) action();
	});
}

void WorkspaceReview::show_menu(int row, float x, float y) {
	if (menu_ != R_INVALID_ID && Rwidget_is_valid(menu_)) Rwidget_destroy(menu_);
	menu_ = Rwidget_create(R_WIDGET_MENU);
	menu_actions_.clear();
	auto add = [this](const std::string& text, const char* keys, std::function<void()> action, bool on = true) {
		const Rid item = Rmenu_add_item(menu_, text.c_str());
		menu_actions_.push_back(std::move(action));
		Rmenu_item_set_clicked_callback(item, &WorkspaceReview::on_menu_item, this);
		Rwidget_set_user_handle(item, reinterpret_cast<void*>(static_cast<uintptr_t>(menu_actions_.size())));
		RKey key;
		Ruint mods;
		if (keys && *keys && CommandRegistry::parse(keys, key, mods)) Rmenu_item_set_shortcut(item, key, mods);
		if (!on) Rwidget_set_enabled(item, R_FALSE);
	};
	const int f = file_at(row);
	const Ref ref = row >= 0 && row < static_cast<int>(refs_.size()) ? refs_[static_cast<size_t>(row)] : Ref{};
	if (ref.kind == RowKind::Note && ref.comment >= 0) {
		const int ci = ref.comment;
		add("Delete Comment", "", [this, ci] {
			if (ci < static_cast<int>(comments_.size())) comments_.erase(comments_.begin() + ci);
			render();
			update_list();
			update_chrome();
		});
		Rmenu_add_separator(menu_);
	}
	int hf = -1;
	const int hunk = hunk_at_cursor(hf);
	add(pane_->has_range() ? "Comment on Lines\xE2\x80\xA6" : "Comment\xE2\x80\xA6", "C", [this] { comment(std::nullopt); }, ref.kind == RowKind::Line);
	add("Open File at This Line", "Enter", [this, row] { open_at_row(row); }, f >= 0);
	Rmenu_add_separator(menu_);
	if (f >= 0) {
		const bool viewed = files_[static_cast<size_t>(f)].viewed;
		add(viewed ? "Mark Not Viewed" : "Mark Viewed", "V", [this, f] { toggle_viewed(f); });
		add(files_[static_cast<size_t>(f)].collapsed ? "Expand File" : "Collapse File", "O", [this, f] { set_collapsed(f, !files_[static_cast<size_t>(f)].collapsed); });
		Rmenu_add_separator(menu_);
	}
	add("Revert Hunk", "", [this, hf, hunk] { revert_hunk(hf, hunk); }, hunk >= 0);
	add("Revert File\xE2\x80\xA6", "", [this, f] { revert_file(f, false); }, f >= 0 && files_[static_cast<size_t>(f)].state != '?');
	add("Undo Revert", "", [this] { undo_revert(); }, !stash_.empty());
	Rmenu_add_separator(menu_);
	add("Copy", "Mod+C", [this] { Rclipboard_set_text(pane_->selected_text().c_str()); });
	if (f >= 0) add("Copy Path", "", [path = files_[static_cast<size_t>(f)].entry.path] { Rclipboard_set_text(path.c_str()); });
	Rmenu_open(menu_, app_.window(), x, y);
}

// ---------------------------------------------------------------------------
//  Reverting
// ---------------------------------------------------------------------------

bool WorkspaceReview::can_write(const File& f) {
	if (const Document* d = app_.docs().find_path(fs::path(f.entry.path)); d && d->modified()) {
		app_.status("{} has unsaved edits in its tab: save or undo them first, then revert.", f.place.rel);
		std::fprintf(stderr, "[test] review: refused, %s has unsaved edits\n", f.place.rel.c_str());
		return false;
	}
	return true;
}

void WorkspaceReview::revert_hunk(int file, int hunk) {
	if (file < 0 || file >= static_cast<int>(files_.size())) return;
	File& f = files_[static_cast<size_t>(file)];
	if (!f.diffed || hunk < 0 || hunk >= static_cast<int>(f.diffed->diff.hunks.size())) return app_.status("No hunk here to revert.");
	if (!can_write(f)) return;
	bool big = false;
	const std::optional<std::string> now = wsfiles::read_small(fs::path(f.entry.path), &big);
	if (!now || big) return app_.status("{} cannot be read: not reverted.", f.place.rel);
	const std::optional<std::string> result = wsreview::revert_hunk(*now, f.diffed->diff, hunk);
	if (!result) {
		app_.status("{} changed since its diff was shown: shown again, try once more.", f.place.rel);
		collect();
		return;
	}
	Stash s{ f.entry.path, now, f.entry, std::nullopt, std::format("hunk {} of {}", hunk + 1, f.place.rel) };
	if (f.entry.base == wsledger::Base::Blob) s.baseline = changes_.baseline(workspace_, f.entry.blob);
	if (!files::write(fs::path(f.entry.path), *result)) return app_.status("{} could not be written.", f.place.rel);
	stash_.push_back(std::move(s));
	app_.status("Reverted {} \xC2\xB7 Undo Revert puts it back", stash_.back().what);
	std::fprintf(stderr, "[test] review: reverted %s\n", stash_.back().what.c_str());
	after_write(f.entry.path);
}

void WorkspaceReview::revert_file(int file, bool confirmed) {
	if (file < 0 || file >= static_cast<int>(files_.size())) return;
	const File f = files_[static_cast<size_t>(file)];
	if (f.state == '?' || f.entry.base == wsledger::Base::None) return app_.status("No baseline was kept for {}: nothing to revert it to.", f.place.rel);
	std::optional<std::string> base;
	if (f.entry.base == wsledger::Base::Blob) {
		base = changes_.baseline(workspace_, f.entry.blob);
		if (!base) return app_.status("The baseline of {} is gone: not reverted.", f.place.rel);
	}
	if (!can_write(f)) return;
	if (!confirmed && confirm_reverts_) {
		const std::string what = f.state == 'A'   ? std::format("{} is new: reverting deletes it.", f.place.rel)
								 : f.state == 'D' ? std::format("{} was deleted: reverting brings it back as it was.", f.place.rel)
												  : std::format("Put {} back as it was before this workspace changed it?", f.place.rel);
		if (!confirm(app_.window(), "Revert File", what + " Undo Revert puts it back during this session.")) return;
	}
	bool big = false;
	const std::optional<std::string> now = wsfiles::read_small(fs::path(f.entry.path), &big);
	if (big) return app_.status("{} is too big to keep for an undo: not reverted.", f.place.rel);
	const fs::path path(f.entry.path);
	std::error_code error;
	if (f.entry.base == wsledger::Base::Absent) {
		fs::remove(path, error);
		if (error) return app_.status("{} could not be deleted: {}", f.place.rel, error.message());
	} else {
		fs::create_directories(path.parent_path(), error);
		if (!files::write(path, *base)) return app_.status("{} could not be written.", f.place.rel);
	}
	stash_.push_back({ f.entry.path, now, f.entry, base, f.place.rel });
	app_.status("Reverted {} \xC2\xB7 Undo Revert puts it back", f.place.rel);
	std::fprintf(stderr, "[test] review: reverted file %s\n", f.place.rel.c_str());
	after_write(f.entry.path);
}

void WorkspaceReview::undo_revert() {
	if (stash_.empty()) return app_.status("No revert to undo.");
	Stash s = stash_.back();
	const fs::path path(s.path);
	if (const Document* d = app_.docs().find_path(path); d && d->modified())
		return app_.status("{} has unsaved edits in its tab: save or undo them first.", files::generic(path.filename()));
	std::error_code error;
	if (s.content) {
		fs::create_directories(path.parent_path(), error);
		if (!files::write(path, *s.content)) return app_.status("{} could not be written.", s.what);
	} else {
		fs::remove(path, error);
	}
	stash_.pop_back();
	changes_.restore_entry(workspace_, s.entry, s.baseline);
	for (auto it = cache_.begin(); it != cache_.end();) it = it->first.starts_with(s.path + "\x1f") ? cache_.erase(it) : std::next(it);
	app_.docs().reload_changed();
	app_.status("Revert undone: {}", s.what);
	std::fprintf(stderr, "[test] review: undid %s\n", s.what.c_str());
	collect();
}

void WorkspaceReview::after_write(const std::string& path) {
	for (auto it = cache_.begin(); it != cache_.end();) it = it->first.starts_with(path + "\x1f") ? cache_.erase(it) : std::next(it);
	changes_.editor_after(fs::path(path)); // back to its baseline: it leaves the ledger
	app_.docs().reload_changed();
	collect();
}

// ---------------------------------------------------------------------------
//  Comments to the bots
// ---------------------------------------------------------------------------

void WorkspaceReview::comment(const std::optional<std::string>& given) {
	if (!is_open()) return;
	int from = 0, to = 0;
	pane_->selection(from, to);
	// the diff lines of one file in the selection
	int file = -1, first = -1, last = -1;
	for (int r = from; r <= to && r < static_cast<int>(refs_.size()); ++r) {
		const Ref& ref = refs_[static_cast<size_t>(r)];
		if (ref.kind != RowKind::Line) continue;
		if (file < 0) file = ref.file;
		if (ref.file != file) break;
		if (first < 0) first = ref.line;
		last = ref.line;
	}
	if (file < 0 || !files_[static_cast<size_t>(file)].diffed) return app_.status("Select lines of a diff (or put the cursor on a hunk) to comment on them.");
	File& f = files_[static_cast<size_t>(file)];
	wsreview::Comment c = wsreview::comment_on(f.diffed->diff, first, last);
	c.path = f.entry.path;
	c.rel = f.place.rel;
	c.session = f.entry.session;
	std::string text;
	if (given) text = *given;
	else {
		const auto asked = prompt_text(app_.window(), "Comment", "On " + wsreview::where(c) + (f.entry.session.empty() ? std::string() : ", for " + bot_name(f.entry.session)), "");
		if (!asked) return;
		text = *asked;
	}
	while (!text.empty() && (text.back() == ' ' || text.back() == '\n')) text.pop_back();
	if (text.empty()) return;
	c.text = text;
	comments_.push_back(std::move(c));
	std::fprintf(stderr, "[test] review: comment on %s (%zu pending)\n", wsreview::where(comments_.back()).c_str(), comments_.size());
	render();
	update_list();
	update_chrome();
}

void WorkspaceReview::send_comments() {
	if (comments_.empty()) return app_.status("No comment to send: select lines in a diff and press C.");
	const std::string front = front_session();
	const auto groups = wsreview::by_session(comments_, front);
	std::vector<wsreview::Comment> kept;
	std::vector<std::string> sent_to;
	size_t sent = 0;
	for (const auto& [key, list] : groups) {
		session::AgentView* v = key.empty() ? nullptr : app_.sessions().session_view(key);
		if (!v && !key.empty() && app_.sessions().find_record(key)) {
			app_.sessions().open_session(key); // its tab again (the conversation resumes)
			v = app_.sessions().session_view(key);
		}
		std::string to = key;
		if (!v && !front.empty() && front != key) { // that session is gone: the workspace's one in front
			v = app_.sessions().session_view(front);
			to = front;
		}
		if (!v || !v->deliver(wsreview::message(list, app_.workspaces().name()))) {
			kept.insert(kept.end(), list.begin(), list.end());
			continue;
		}
		sent += list.size();
		sent_to.push_back(bot_name(to));
		std::fprintf(stderr, "[test] review: sent %zu comment(s) to %s\n", list.size(), to.c_str());
	}
	comments_ = std::move(kept);
	if (sent == 0) app_.status("No bot session to send the comments to: start one in this workspace, then Send again.");
	else {
		std::string names;
		for (const std::string& n : sent_to) names += (names.empty() ? "" : ", ") + n;
		app_.status("Sent {} to {}{}", plural(sent, "comment"), names, comments_.empty() ? std::string() : std::format(" \xC2\xB7 {} kept (no session to take them)", comments_.size()));
	}
	render();
	update_list();
	update_chrome();
}

// ---------------------------------------------------------------------------
//  Tests
// ---------------------------------------------------------------------------

void WorkspaceReview::test(const std::string& what) {
	if (what == "open") return open();
	if (what.starts_with("open:")) return open(what.substr(5));
	if (!is_open()) {
		std::fprintf(stderr, "review: not open\n");
		return;
	}
	confirm_reverts_ = false;
	const int cur = file_at(pane_->cursor());
	if (what == "dump") {
		size_t viewed = 0;
		for (const File& f : files_) viewed += f.viewed ? 1 : 0;
		std::fprintf(stderr, "review: ws=%s files=%zu shown=%zu rows=%zu %s comments=%zu stash=%zu cursor=%d file=%d\n", workspace_.c_str(), files_.size(),
			shown().size(), refs_.size(), wsreview::progress(viewed, files_.size()).c_str(), comments_.size(), stash_.size(), pane_->cursor(), cur);
		for (size_t i = 0; i < files_.size(); ++i) {
			const File& f = files_[i];
			std::fprintf(stderr, "review:   [%zu] %c %s service=%s +%d -%d viewed=%d collapsed=%d diff=%s hunks=%zu origin=%s session=%s row=%d\n", i, f.state,
				f.place.rel.c_str(), f.place.service.c_str(), f.added, f.removed, f.viewed ? 1 : 0, f.collapsed ? 1 : 0,
				f.diffed ? (f.diffed->note.empty() ? "yes" : f.diffed->note.c_str()) : (f.loading ? "loading" : "no"), f.diffed ? f.diffed->diff.hunks.size() : 0,
				std::string(wsledger::origin_name(f.entry.origin)).c_str(), f.entry.session.c_str(), header_row(static_cast<int>(i)));
		}
		for (const wsreview::Comment& c : comments_) std::fprintf(stderr, "review:   comment %s -> %s: %s\n", wsreview::where(c).c_str(), c.session.c_str(), c.text.c_str());
	} else if (what.starts_with("file:")) {
		const std::vector<int> list = shown();
		const size_t n = static_cast<size_t>(std::atoi(what.substr(5).c_str()));
		if (n < list.size()) go_to_file(list[n]);
	} else if (what == "next") step_file(1);
	else if (what == "prev") step_file(-1);
	else if (what == "nexthunk") step_hunk(1);
	else if (what == "prevhunk") step_hunk(-1);
	else if (what == "viewed") {
		if (cur >= 0) toggle_viewed(cur);
	} else if (what.starts_with("select:")) { // select:<a>:<b>, rows of the cursor's file counted from its bar (1: its first hunk's header)
		const std::string arg = what.substr(7);
		const int a = std::atoi(arg.c_str());
		const size_t colon = arg.find(':');
		const int b = colon == std::string::npos ? a : std::atoi(arg.c_str() + colon + 1);
		const int h = header_row(cur);
		if (h >= 0 && h + b < static_cast<int>(refs_.size()) && file_at(h + b) == cur) {
			pane_->set_cursor(h + a);
			pane_->set_cursor(h + b, true);
		} else {
			std::fprintf(stderr, "review: no such rows %d..%d\n", a, b);
		}
	} else if (what.starts_with("comment:")) {
		comment(what.substr(8));
	} else if (what == "send") {
		send_comments();
	} else if (what.starts_with("revert-hunk")) {
		const int n = what.size() > 12 ? std::atoi(what.substr(12).c_str()) : -1;
		int f = -1;
		int h = hunk_at_cursor(f);
		if (n >= 0) {
			f = cur;
			h = n;
		}
		revert_hunk(f, h);
	} else if (what == "revert-file") {
		revert_file(cur, true);
	} else if (what == "undo") {
		undo_revert();
	} else if (what.starts_with("filter:")) {
		filter_state_.text = what.substr(7);
		Rtext_input_set_text(filter_, filter_state_.text.c_str());
		render();
		update_list();
	} else if (what.starts_with("who:")) {
		const std::string w = what.substr(4);
		using wsreview::Who;
		filter_state_.who = w == "bots" ? Who::Bots : w == "commands" ? Who::Commands : w == "me" ? Who::Me : w.starts_with("session:") ? Who::Session : Who::All;
		filter_state_.session = w.starts_with("session:") ? w.substr(8) : std::string();
		if (w == "session:first" && !who_sessions_.empty()) filter_state_.session = who_sessions_.front();
		who_sessions_.clear(); // the combo filled again, its selection with it
		fill_who();
		render();
		update_list();
	} else if (what == "collapse" || what == "expand") {
		for (File& f : files_) f.collapsed = what == "collapse";
		render();
		load_visible();
	} else if (what == "showall") {
		if (cur >= 0) {
			files_[static_cast<size_t>(cur)].show_all = true;
			render();
		}
	} else if (what == "menu") {
		float x = 0, y = 0, w = 0, h = 0;
		Rwidget_get_rect(pane_->widget(), &x, &y, &w, &h);
		show_menu(pane_->cursor(), x + 200.0f, y + 120.0f);
	}
	update_chrome();
}

} // namespace ed
