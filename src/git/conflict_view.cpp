#include "git/conflict_view.hpp"

#include "core/appearance.hpp"

#include "app/editor_app.hpp"
#include "app/layout.hpp"
#include "core/files.hpp"
#include "core/process.hpp"
#include "core/modal_panel.hpp"
#include "core/raven.hpp"
#include "core/ui_kit.hpp"
#include "editor/document_manager.hpp"
#include "git/git.hpp"
#include "git/line_pane.hpp"

#include <algorithm>
#include <cmath>
#include <format>

namespace ed {

using merge3::Chunk;
using merge3::Kind;
using merge3::State;
using Side = merge3::Side;

namespace {

#ifdef __APPLE__
constexpr Ruint kMod = R_MOD_SUPER;
#else
constexpr Ruint kMod = R_MOD_CTRL;
#endif

struct Rgb {
	float r, g, b;
};

// the blocks' colors (IntelliJ's meaning, our palette)
Rgb kind_color(Kind kind) {
	switch (kind) {
	case Kind::Conflict: return { 0.80f, 0.36f, 0.30f };
	case Kind::Modified: return { 0.36f, 0.56f, 0.95f };
	case Kind::Added: return { 0.36f, 0.72f, 0.42f };
	case Kind::Deleted: return { 0.60f, 0.62f, 0.68f };
	}
	return { 0.6f, 0.6f, 0.6f };
}

LinePane::Tint kind_tint(Kind kind) {
	switch (kind) {
	case Kind::Conflict: return LinePane::Tint::MergeConflict;
	case Kind::Modified: return LinePane::Tint::MergeModified;
	case Kind::Added: return LinePane::Tint::MergeAdded;
	case Kind::Deleted: return LinePane::Tint::MergeDeleted;
	}
	return LinePane::Tint::None;
}

uint32_t rgba(Rgb c, float a) {
	auto b = [](float v) { return static_cast<uint32_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
	return (b(c.r) << 24) | (b(c.g) << 16) | (b(c.b) << 8) | b(a);
}

std::string expand_tabs(std::string_view text, int tab = 4) {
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

std::string with_crlf(std::string_view text) {
	std::string out;
	out.reserve(text.size() + text.size() / 32);
	for (size_t i = 0; i < text.size(); ++i) {
		if (text[i] == '\n' && (i == 0 || text[i - 1] != '\r')) out += '\r';
		out += text[i];
	}
	return out;
}

// the bytes of `line` that differ from `base` (common prefix and suffix left out)
void changed_span(const std::string& base, const std::string& line, int& from, int& to) {
	size_t p = 0;
	while (p < base.size() && p < line.size() && base[p] == line[p]) ++p;
	size_t s = 0;
	while (s < base.size() - p && s < line.size() - p && base[base.size() - 1 - s] == line[line.size() - 1 - s]) ++s;
	from = static_cast<int>(p);
	to = static_cast<int>(line.size() - s);
	if (to <= from) from = to = -1;
}

const char* side_status(char letter) {
	switch (letter) {
	case 'U': return "Modified";
	case 'A': return "Added";
	case 'D': return "Deleted";
	default: return "Unchanged";
	}
}

} // namespace

// ---------------------------------------------------------------------------
//  The 3-way merge window
// ---------------------------------------------------------------------------

ConflictView::ConflictView(EditorApp& app, Git& git) : app_(app), git_(git) {}

ConflictView::~ConflictView() {
	*alive_ = false;
	if (!Ris_initialized()) return;
	if (result_ != R_INVALID_ID && Rwidget_is_valid(result_)) {
		Rtext_editor_set_changed_callback(result_, nullptr, nullptr);
		Rwidget_set_event_callback(result_, nullptr, nullptr);
	}
	for (int k = 0; k < 2; ++k) {
		for (Rid w : { gutters_[k], maps_[k] }) {
			if (w != R_INVALID_ID && Rwidget_is_valid(w)) {
				Rcustom_set_paint_callback(w, nullptr, nullptr);
				Rwidget_set_event_callback(w, nullptr, nullptr);
			}
		}
	}
}

void ConflictView::init() {
	auto& c = app_.commands();
	auto open = [this] { return open_in_front(); };
	c.add("merge.next", "Merge: Next Change", "", [this] {
		const int next = doc_.next_unresolved(current_, 1);
		go_to(next >= 0 ? next : (doc_.count() > 0 ? (current_ + 1) % doc_.count() : -1));
	}, open);
	c.add("merge.prev", "Merge: Previous Change", "", [this] {
		const int prev = doc_.next_unresolved(current_, -1);
		go_to(prev >= 0 ? prev : (doc_.count() > 0 ? (current_ + doc_.count() - 1) % doc_.count() : -1));
	}, open);
	c.add("merge.accept_ours", "Merge: Apply the Left Change", "", [this] { apply(current_, Side::Ours); }, open);
	c.add("merge.accept_theirs", "Merge: Apply the Right Change", "", [this] { apply(current_, Side::Theirs); }, open);
	c.add("merge.ignore_ours", "Merge: Ignore the Left Change", "", [this] { ignore(current_, Side::Ours); }, open);
	c.add("merge.ignore_theirs", "Merge: Ignore the Right Change", "", [this] { ignore(current_, Side::Theirs); }, open);
	c.add("merge.apply_left", "Merge: Apply Non-Conflicting Changes from the Left", "", [this] { apply_non_conflicting(false, Side::Ours); }, open);
	c.add("merge.apply_right", "Merge: Apply Non-Conflicting Changes from the Right", "", [this] { apply_non_conflicting(false, Side::Theirs); }, open);
	c.add("merge.apply_all", "Merge: Apply All Non-Conflicting Changes", "", [this] { apply_non_conflicting(true, Side::Ours); }, open);
	c.add("merge.resolve_simple", "Merge: Resolve Simple Conflicts", "", [this] {
		const int n = doc_.resolve_simple();
		replay_changes();
		refresh();
		app_.status(n > 0 ? std::format("{} conflict(s) merged automatically.", n) : std::string("No conflict here merges by itself."));
	}, open);
	c.add("merge.accept_left_file", "Merge: Accept Left (Whole File)", "", [this] { accept_file(Side::Ours); }, open);
	c.add("merge.accept_right_file", "Merge: Accept Right (Whole File)", "", [this] { accept_file(Side::Theirs); }, open);
	c.add("merge.highlight", "Merge: Highlight Words / Lines / None", "", [this] {
		highlight_ = (highlight_ + 1) % 3;
		static const char* const kNames[] = { "Highlight words \xE2\x96\xBE", "Highlight lines \xE2\x96\xBE", "Highlight nothing \xE2\x96\xBE" };
		Rbutton_set_text(words_, kNames[highlight_]);
		fill_sides();
	}, open);
	c.add("merge.save", "Merge: Apply (Write the Result and Mark Resolved)", "", [this] { save_and_stage(); }, open);
	c.add("merge.cancel", "Merge: Close Without Applying", "", [this] { close(); }, open);
}

bool ConflictView::open_in_front() const { return root_ != R_INVALID_ID && Ris_initialized() && Rwidget_is_valid(root_); }

bool ConflictView::build() {
	if (open_in_front()) return true;
	ours_.reset();
	theirs_.reset();
	const std::string xml = files::generic(app_.ui_dir() / "panels" / "git_conflicts.xml");
	root_ = Rwidget_create_from_xml_file(xml.c_str());
	if (root_ == R_INVALID_ID) return false;
	title_ = find_widget(root_, "conflict.title");
	counter_ = find_widget(root_, "conflict.counter");
	position_ = find_widget(root_, "conflict.position");
	words_ = find_widget(root_, "conflict.words");
	ours_label_ = find_widget(root_, "conflict.ours.label");
	theirs_label_ = find_widget(root_, "conflict.theirs.label");
	result_ = find_widget(root_, "conflict.result");
	// the result is a canvas between the two sides: no frame, no focus ring
	Rwidget_set_metric(result_, R_METRIC_BORDER_WIDTH, 0.0f);

	const Rid font = app_.code_font() != R_INVALID_ID ? app_.code_font() : Rfont_get_monospace();
	const float size = app_.config().font_size;
	Rtext_editor_set_font(result_, font, size);
	Rtext_editor_set_tab_size(result_, app_.config().tab_size);
	Rtext_editor_set_changed_callback(result_, &ConflictView::on_result_changed, this);
	Rwidget_set_event_callback(result_, &ConflictView::on_result_event, this);

	for (Side side : { Side::Ours, Side::Theirs }) {
		auto pane = std::make_unique<LinePane>(font, size);
		pane->set_gutters(0); // the numbers are in the gutters between the panes
		const Rid host = find_widget(root_, side == Side::Ours ? "conflict.ours.host" : "conflict.theirs.host");
		Rwidget_add_child(host, pane->widget());
		Rslot_set_fill(pane->widget(), 1.0f);
		LinePane* p = pane.get();
		pane->on_activate = [this, p, side](int row) {
			const int chunk = p->rows()[static_cast<size_t>(row)].tag;
			if (chunk >= 0) apply(chunk, side);
		};
		pane->on_cursor = [this, p] {
			if (p->rows().empty()) return;
			const int chunk = p->rows()[static_cast<size_t>(p->cursor())].tag;
			if (chunk >= 0 && chunk != current_) {
				current_ = chunk;
				refresh();
			}
		};
		pane->on_scroll = [this, side] { sync_from(side == Side::Ours ? 0 : 2); };
		pane->on_key = [this](const REvent& event) { return handle_key(event); };
		(side == Side::Ours ? ours_ : theirs_) = std::move(pane);
	}
	// the painted strips: gutters between the panes, maps of the changes at the edges
	auto strip = [this](const char* host_name, bool left, bool gutter) {
		const Rid host = find_widget(root_, host_name);
		const Rid w = Rwidget_create(R_WIDGET_CUSTOM);
		Rwidget_add_child(host, w);
		Rslot_set_fill(w, 1.0f);
		struct Ctx {
			ConflictView* self;
			bool left, gutter;
		};
		auto* ctx = new Ctx{ this, left, gutter };
		Rcustom_set_paint_callback(w, [](Rid, RPainter* painter, float width, float height, void* user) {
			auto* c = static_cast<Ctx*>(user);
			if (c->gutter) c->self->paint_gutter(c->left, painter, width, height);
			else c->self->paint_map(c->left, painter, width, height);
		}, ctx);
		Rwidget_set_event_callback(w, [](Rid, const REvent* event, void* user) -> int {
			auto* c = static_cast<Ctx*>(user);
			if (event->type == R_EVENT_MOUSE_WHEEL) {
				// a wheel over a strip scrolls the result (and the sides with it)
				float lh = 18.0f;
				const float top = Rtext_editor_get_top_line(c->self->result_, &lh, nullptr);
				Rtext_editor_set_top_line(c->self->result_, std::max(0.0f, top - event->wheel_y * 3.0f));
				c->self->sync_from(1);
				return R_TRUE;
			}
			if (event->type != R_EVENT_MOUSE_DOWN) return R_FALSE;
			if (c->gutter) return c->self->gutter_event(c->left, *event) ? R_TRUE : R_FALSE;
			// a map: to the change nearest to that height of the file
			float x = 0, y = 0, w = 0, h = 0;
			Rwidget_get_rect(c->self->maps_[c->left ? 0 : 1], &x, &y, &w, &h);
			const auto& lines = c->self->doc_.lines(c->left ? Side::Ours : Side::Theirs);
			const float line = h > 0.0f ? event->local_y / h * static_cast<float>(lines.size()) : 0.0f;
			int best = -1;
			float distance = 1e9f;
			for (int k = 0; k < c->self->doc_.count(); ++k) {
				const auto& r = c->left ? c->self->doc_.chunks()[static_cast<size_t>(k)].ours : c->self->doc_.chunks()[static_cast<size_t>(k)].theirs;
				const float d = std::fabs(static_cast<float>(r.start) - line);
				if (d < distance) {
					distance = d;
					best = k;
				}
			}
			c->self->go_to(best);
			return R_TRUE;
		}, ctx);
		Rwidget_set_destroy_callback(w, [](Rid, void* user) { delete static_cast<Ctx*>(user); }, ctx);
		return w;
	};
	gutters_[0] = strip("conflict.gutter.left", true, true);
	gutters_[1] = strip("conflict.gutter.right", false, true);
	maps_[0] = strip("conflict.map.left", true, false);
	maps_[1] = strip("conflict.map.right", false, false);

	const DocumentManager& docs = app_.docs();
	Rtab_view_add_tab(docs.pane(docs.active_pane()).tabs, "Merge", root_);
	return true;
}

void ConflictView::open(const std::string& path) {
	if (!build()) return;
	const std::string title = "Merge \xC2\xB7 " + fs::path(path).filename().string();
	for (int i = 0; i < DocumentManager::kPanes; ++i) {
		const Rid tabs = app_.docs().pane(i).tabs;
		if (Rtab_view_find_tab(tabs, root_) < 0) continue;
		Rtab_view_set_tab_title(tabs, root_, title.c_str());
		Rtab_view_show_tab(tabs, root_);
	}
	// the three versions from the index: :1 base (none for add/add), :2 yours, :3 theirs
	path_ = path;
	auto texts = std::make_shared<std::array<std::string, 3>>();
	auto left = std::make_shared<int>(3);
	std::weak_ptr<bool> alive = alive_;
	for (int stage = 1; stage <= 3; ++stage) {
		git_.run({ "show", std::format(":{}:{}", stage, path) }, [this, alive, texts, left, stage, path](const ProcessResult& r) {
			if (alive.expired() || !*alive.lock()) return;
			if (r.exit_code == 0) (*texts)[static_cast<size_t>(stage - 1)] = r.out;
			if (--*left > 0 || path != path_ || !open_in_front()) return;
			load(path, std::move((*texts)[0]), std::move((*texts)[1]), std::move((*texts)[2]));
		});
	}
}

void ConflictView::load(const std::string& path, std::string base, std::string ours, std::string theirs) {
	doc_.init(base, ours, theirs);
	kind_.clear();
	for (const auto& e : git_.status().entries) {
		if (e.path == path) kind_ = gitmodel::conflict_kind(e);
	}
	// the sides named after the branches: in a rebase "yours" is the branch rebased onto,
	// "theirs" the commit being replayed (git's naming, upside down for most people)
	const gitmodel::Operation& op = git_.operation();
	const std::string branch = git_.branch().empty() || git_.branch() == "(detached)" ? std::string("HEAD") : git_.branch();
	std::string ours_name = branch, theirs_name = op.incoming.empty() ? std::string("theirs") : op.incoming;
	if (op.kind == gitmodel::Operation::Kind::Rebase) {
		ours_name = (op.incoming.empty() ? std::string("upstream") : op.incoming) + " (rebased onto)";
		theirs_name = (op.head_name.empty() ? std::string("your commit") : op.head_name) + " (being replayed)";
	}
	set_text(ours_label_, "Yours \xC2\xB7 " + ours_name + " (read-only)");
	set_text(theirs_label_, "Changes from " + theirs_name + " (read-only)");
	set_text(title_, "Result \xC2\xB7 " + path + (kind_.empty() ? std::string() : " \xC2\xB7 " + kind_));

	applying_ = true;
	Rtext_editor_set_text(result_, doc_.result_text().c_str());
	applying_ = false;
	if (const char* language = Rlanguage_for_file(path.c_str())) Rtext_editor_set_language(result_, language);
	fill_sides();
	current_ = std::max(0, doc_.next_unresolved(-1, 1));
	refresh();
	go_to(current_);
	Rwidget_focus(result_);
}

void ConflictView::fill_sides() {
	const char* language = Rlanguage_for_file(path_.c_str());
	for (Side side : { Side::Ours, Side::Theirs }) {
		LinePane* pane = side == Side::Ours ? ours_.get() : theirs_.get();
		if (!pane) continue;
		const uint8_t lang = language ? pane->language_id(language) : 0;
		const auto& lines = doc_.lines(side);
		std::vector<LinePane::Row> rows(lines.size());
		for (size_t k = 0; k < lines.size(); ++k) {
			rows[k].text = expand_tabs(lines[k]);
			rows[k].lang = lang;
		}
		for (int c = 0; c < doc_.count(); ++c) {
			const Chunk& ch = doc_.chunks()[static_cast<size_t>(c)];
			if (ch.side(side) == State::None) continue;
			const merge3::Range& r = side == Side::Ours ? ch.ours : ch.theirs;
			const bool open = !ch.resolved() && ch.side(side) == State::Pending;
			for (int l = r.start; l < r.end && l < static_cast<int>(rows.size()); ++l) {
				LinePane::Row& row = rows[static_cast<size_t>(l)];
				row.tag = c;
				if (!open || highlight_ == 2) continue;
				row.tint = kind_tint(ch.kind);
				// the words that changed against the ancestor's line at the same place
				const int b = ch.base.start + (l - r.start);
				if (highlight_ == 0 && b < ch.base.end && b < static_cast<int>(doc_.base().size()) &&
					(ch.kind == Kind::Modified || ch.kind == Kind::Conflict)) {
					changed_span(expand_tabs(doc_.base()[static_cast<size_t>(b)]), row.text, row.mark_from, row.mark_to);
				}
			}
		}
		pane->set_rows(std::move(rows), true);
	}
	repaint_gutters();
}

void ConflictView::refresh() {
	if (!open_in_front()) return;
	// the result's lines: the color of each change still to decide
	const int lines = static_cast<int>(doc_.result().size());
	std::vector<uint32_t> bgs(static_cast<size_t>(std::max(lines, 1)), 0);
	for (const Chunk& c : doc_.chunks()) {
		if (c.resolved()) continue;
		for (int l = c.result.start; l < c.result.end && l < lines; ++l) bgs[static_cast<size_t>(l)] = rgba(kind_color(c.kind), 0.26f);
	}
	Rtext_editor_set_line_backgrounds(result_, bgs.data(), static_cast<int>(bgs.size()));
	const int changes = doc_.unresolved(), conflicts = doc_.unresolved_conflicts();
	set_text(counter_, changes == 0 ? std::string("All changes processed")
									: std::format("{} change{}. {} conflict{}", changes, changes == 1 ? "" : "s", conflicts, conflicts == 1 ? "" : "s"));
	set_class(counter_, "t-emerald", changes == 0);
	set_text(position_, doc_.count() == 0 ? (kind_.empty() ? std::string("no difference") : kind_)
										   : std::format("change {} of {}", std::clamp(current_ + 1, 1, doc_.count()), doc_.count()));
	fill_sides();
}

void ConflictView::replay_changes() {
	const std::vector<merge3::Change> changes = doc_.take_changes();
	if (changes.empty()) return;
	applying_ = true;
	for (const merge3::Change& change : changes) {
		// lines [from, from + removed) -> inserted, as one undoable edit of the editor
		const int line_count = Rtext_editor_get_line_count(result_);
		std::string text;
		for (const auto& l : change.inserted) text += l + "\n";
		int l1 = change.from, c1 = 0, l2 = change.from + change.removed, c2 = 0;
		if (l2 >= line_count) {
			// to the end of the text: the last line has no newline after it
			l2 = std::max(0, line_count - 1);
			const char* last = Rtext_editor_get_line(result_, l2);
			c2 = last ? static_cast<int>(std::string_view(last).size()) : 0;
			if (l1 >= line_count && line_count > 0) {
				l1 = l2;
				c1 = c2;
				text = "\n" + text;
			}
			if (!text.empty() && text.back() == '\n' && !(l1 == l2 && c1 == c2 && l1 == line_count - 1 && change.removed == 0)) text.pop_back();
		}
		Rtext_editor_select(result_, l1, c1, l2, c2);
		Rtext_editor_insert_text(result_, text.c_str());
	}
	applying_ = false;
	// the editor is the truth (line ends): the model follows it
	if (const char* after = Rtext_editor_get_text(result_)) doc_.sync_to(after);
}

void ConflictView::go_to(int chunk) {
	if (chunk < 0 || chunk >= doc_.count()) return;
	current_ = chunk;
	const Chunk& c = doc_.chunks()[static_cast<size_t>(chunk)];
	Rtext_editor_scroll_to_line(result_, c.result.start);
	Rtext_editor_set_cursor(result_, c.result.start, 0);
	sync_from(1);
	refresh();
}

void ConflictView::apply(int chunk, Side side) {
	if (!doc_.apply(chunk, side)) return;
	replay_changes();
	current_ = chunk;
	refresh();
}

void ConflictView::ignore(int chunk, Side side) {
	if (!doc_.ignore(chunk, side)) return;
	current_ = chunk;
	refresh();
}

void ConflictView::apply_non_conflicting(bool all, Side side) {
	const int n = doc_.apply_non_conflicting(all, side);
	replay_changes();
	refresh();
	app_.status(n > 0 ? std::format("{} non-conflicting change(s) applied.", n) : std::string("No non-conflicting change left there."));
}

void ConflictView::accept_file(Side side) {
	doc_.accept_file(side);
	replay_changes();
	refresh();
}

void ConflictView::save_and_stage() {
	if (!open_in_front()) return;
	const int left = doc_.unresolved();
	if (left > 0 && !confirm(app_.window(), "Apply the merge",
						std::format("{} change(s) were neither applied nor ignored ({} conflict(s)). Apply the result as it is?", left,
							doc_.unresolved_conflicts())))
		return;
	const char* now = Rtext_editor_get_text(result_);
	const std::string text = now ? now : "";
	const fs::path file = git_.absolute(path_);
	std::string data = doc_.crlf() ? with_crlf(text) : text;
	// a remote repository: written by its server off the UI thread, then the same steps
	if (is_remote_cwd(file)) {
		std::weak_ptr<bool> alive = alive_;
		run_async([this, alive, file, data = std::move(data)] {
			const bool ok = files::write(file, data);
			post_ui([this, alive, file, ok] {
				const auto a = alive.lock();
				if (a && *a) after_save(file, ok);
			});
		});
		return;
	}
	after_save(file, files::write(file, data));
}

void ConflictView::after_save(const fs::path& file, bool written) {
	if (!written) {
		app_.status("Cannot write {}", path_);
		return;
	}
	if (Document* doc = app_.docs().find_path(file); doc && !doc->modified()) app_.docs().reload_from_disk(*doc);
	git_.stage({ path_ });
	app_.status("{}: merged and marked resolved.", path_);
	const std::string done = path_;
	close();
	// back to the list while conflicts are left; none: Git Studio, to continue
	if (!git_.next_conflict(done).empty()) {
		git_.show_conflicts();
		return;
	}
	const gitmodel::Operation& op = git_.operation();
	app_.status("Every conflict is resolved: {} can go on (Git Studio \xE2\x80\xBA Continue).", op.active() ? gitmodel::operation_verb(op.kind) : "the merge");
	app_.layout().open_panel(ToolPanel::Git);
}

void ConflictView::close() {
	if (!open_in_front()) return;
	Rwidget_destroy(root_);
	root_ = R_INVALID_ID;
	ours_.reset();
	theirs_.reset();
	gutters_[0] = gutters_[1] = maps_[0] = maps_[1] = R_INVALID_ID;
}

// ---- scrolling together, block by block ----

float ConflictView::result_top() const { return Rtext_editor_get_top_line(result_, nullptr, nullptr); }

// a line of one pane to the same place in another: straight between the edges of the blocks
float ConflictView::map_line(float line, int from, int to) const {
	auto at = [&](const Chunk& c, int pane, bool end) {
		const merge3::Range& r = pane == 0 ? c.ours : pane == 1 ? c.result : c.theirs;
		return static_cast<float>(end ? r.end : r.start);
	};
	auto total = [&](int pane) {
		return static_cast<float>(pane == 0 ? doc_.lines(Side::Ours).size() : pane == 1 ? doc_.result().size() : doc_.lines(Side::Theirs).size());
	};
	float a0 = 0.0f, b0 = 0.0f;
	for (const Chunk& c : doc_.chunks()) {
		for (bool end : { false, true }) {
			const float a1 = at(c, from, end), b1 = at(c, to, end);
			if (line <= a1) {
				if (a1 - a0 < 0.001f) return b0;
				return b0 + (line - a0) / (a1 - a0) * (b1 - b0);
			}
			a0 = a1;
			b0 = b1;
		}
	}
	const float a1 = total(from), b1 = total(to);
	if (a1 - a0 < 0.001f) return b0 + (line - a0);
	return b0 + (line - a0) / (a1 - a0) * (b1 - b0);
}

void ConflictView::sync_from(int pane) {
	if (syncing_ || !open_in_front() || !ours_ || !theirs_) return;
	syncing_ = true;
	const float top = pane == 0 ? ours_->top() : pane == 1 ? result_top() : theirs_->top();
	if (pane != 0) ours_->set_top(std::max(0.0f, map_line(top, pane, 0)));
	if (pane != 2) theirs_->set_top(std::max(0.0f, map_line(top, pane, 2)));
	if (pane != 1) Rtext_editor_set_top_line(result_, std::max(0.0f, map_line(top, pane, 1)));
	syncing_ = false;
	repaint_gutters();
}

void ConflictView::repaint_gutters() const {
	for (Rid w : { gutters_[0], gutters_[1], maps_[0], maps_[1] }) {
		if (w != R_INVALID_ID && Rwidget_is_valid(w)) Rwidget_invalidate(w);
	}
}

// ---- the gutters between the panes ----

namespace {

struct GutterLayout {
	float side_numbers, actions, band, result_numbers; // widths, from the side pane's edge
};

GutterLayout gutter_layout(float width, float cell) {
	GutterLayout g;
	g.side_numbers = cell * 5.0f;
	g.result_numbers = cell * 5.0f;
	g.actions = cell * 4.4f;
	g.band = std::max(10.0f, width - g.side_numbers - g.result_numbers - g.actions);
	return g;
}

} // namespace

void ConflictView::paint_gutter(bool left, RPainter* painter, float width, float height) {
	if (!ours_ || !theirs_) return;
	const Side side = left ? Side::Ours : Side::Theirs;
	LinePane* pane = left ? ours_.get() : theirs_.get();
	const Rid font = app_.code_font() != R_INVALID_ID ? app_.code_font() : Rfont_get_monospace();
	const float size = std::max(9.0f, app_.config().font_size - 1.0f);
	float cell = 7.0f, th = 13.0f;
	{
		float w = 0, h = 0;
		Rfont_measure_text(font, size, "00000", &w, &h);
		cell = w > 0 ? w / 5.0f : size * 0.6f;
		th = h > 0 ? h : size * 1.2f;
	}
	const GutterLayout g = gutter_layout(width, cell);
	// x of each column: left gutter: [side numbers][actions][band][result numbers]; right: mirrored
	const float side_x0 = left ? 0.0f : width - g.side_numbers;
	const float result_x0 = left ? width - g.result_numbers : 0.0f;
	const float band_a = left ? g.side_numbers + g.actions : g.result_numbers; // the band's left edge
	const float band_b = band_a + g.band;
	const float actions_x = left ? g.side_numbers : g.result_numbers + g.band;

	const float side_lh = pane->line_height(), side_top = pane->top();
	float res_lh = 18.0f, res_area = 0.0f;
	const float res_top = Rtext_editor_get_top_line(result_, &res_lh, &res_area);
	auto side_y = [&](int line) { return (static_cast<float>(line) - side_top) * side_lh; };
	auto res_y = [&](int line) { return res_area + (static_cast<float>(line) - res_top) * res_lh; };
	const auto pal = appearance::palette();
	const Rgb dim{ pal.dim.r, pal.dim.g, pal.dim.b };
	const Rgb ink{ pal.text.r, pal.text.g, pal.text.b };

	// the blocks: a band from the side's lines to the result's, filled, with curved edges
	for (int k = 0; k < doc_.count(); ++k) {
		const Chunk& c = doc_.chunks()[static_cast<size_t>(k)];
		// a conflict keeps the other side's actions after one was applied (both: it goes below)
		if (c.side(side) != State::Pending || (c.resolved() && !c.conflict()) || c.edited) continue;
		const merge3::Range& r = left ? c.ours : c.theirs;
		float s0 = side_y(r.start), s1 = side_y(r.end);
		float q0 = res_y(c.result.start), q1 = res_y(c.result.end);
		if ((s1 < 0 && q1 < 0) || (s0 > height && q0 > height)) continue;
		const Rgb col = kind_color(c.kind);
		const float alpha = c.resolved() ? 0.12f : k == current_ ? 0.42f : 0.28f;
		// the side's and the result's number columns, tinted at their lines
		if (s1 > s0) Rdraw_rect(painter, side_x0, s0, g.side_numbers, s1 - s0, 0, col.r, col.g, col.b, alpha);
		if (s1 > s0) Rdraw_rect(painter, actions_x, s0, g.actions, s1 - s0, 0, col.r, col.g, col.b, alpha);
		if (q1 > q0) Rdraw_rect(painter, result_x0, q0, g.result_numbers, q1 - q0, 0, col.r, col.g, col.b, alpha);
		// the band: strips between the two ranges, eased (smoothstep) like a curve
		const float ya0 = left ? s0 : q0, ya1 = left ? s1 : q1; // at band_a
		const float yb0 = left ? q0 : s0, yb1 = left ? q1 : s1; // at band_b
		constexpr int kSteps = 14;
		for (int i = 0; i < kSteps; ++i) {
			auto ease = [](float t) { return t * t * (3.0f - 2.0f * t); };
			const float t0 = static_cast<float>(i) / kSteps, t1 = static_cast<float>(i + 1) / kSteps;
			const float x0 = band_a + (band_b - band_a) * t0, x1 = band_a + (band_b - band_a) * t1;
			const float top0 = ya0 + (yb0 - ya0) * ease(t0), top1 = ya0 + (yb0 - ya0) * ease(t1);
			const float bot0 = ya1 + (yb1 - ya1) * ease(t0), bot1 = ya1 + (yb1 - ya1) * ease(t1);
			Rdraw_triangle(painter, x0, top0, x1, top1, x1, bot1, col.r, col.g, col.b, alpha);
			Rdraw_triangle(painter, x0, top0, x1, bot1, x0, bot0, col.r, col.g, col.b, alpha);
		}
		// the edges, so an empty range (an insertion point) still shows
		const float mid = (band_a + band_b) * 0.5f;
		Rdraw_curve(painter, band_a, ya0, mid, ya0, mid, yb0, band_b, yb0, 1.0f, col.r, col.g, col.b, 0.85f);
		Rdraw_curve(painter, band_a, ya1, mid, ya1, mid, yb1, band_b, yb1, 1.0f, col.r, col.g, col.b, 0.85f);
		if (s1 <= s0) Rdraw_line(painter, side_x0, s0, side_x0 + g.side_numbers + g.actions, s0, 1.5f, col.r, col.g, col.b, 0.9f);
		if (q1 <= q0) Rdraw_line(painter, result_x0, q0, result_x0 + g.result_numbers, q0, 1.5f, col.r, col.g, col.b, 0.9f);
		// the actions: left "✕ »", right "« ✕"
		const float ay = s0 + std::floor((side_lh - th) * 0.5f);
		const char* first = left ? "\xE2\x9C\x95" : "\xC2\xAB";
		const char* second = left ? "\xC2\xBB" : "\xE2\x9C\x95";
		Rdraw_text(painter, font, size + 1.0f, actions_x + cell * 0.6f, ay, first, ink.r, ink.g, ink.b, 0.95f);
		Rdraw_text(painter, font, size + 1.0f, actions_x + cell * 2.5f, ay, second, ink.r, ink.g, ink.b, 0.95f);
		// a conflict that merges by itself: the magic wand at the result's lines (left gutter)
		if (left && c.conflict() && doc_.simple(k)) {
			const float wy = q0 + std::floor((res_lh - th) * 0.5f);
			Rdraw_text(painter, font, size + 1.0f, result_x0 - cell * 1.6f, wy, "\xE2\x9C\xA6", pal.amber.r, pal.amber.g, pal.amber.b, 1.0f);
		}
	}
	// line numbers: the side's, the result's
	char number[16];
	const int side_first = std::max(0, static_cast<int>(side_top)), side_last = std::min(static_cast<int>(pane->rows().size()), static_cast<int>(side_top + height / side_lh) + 2);
	for (int l = side_first; l < side_last; ++l) {
		const int n = std::snprintf(number, sizeof(number), "%d", l + 1);
		const float x = left ? side_x0 + g.side_numbers - 6.0f - static_cast<float>(n) * cell : side_x0 + 6.0f;
		Rdraw_text(painter, font, size, x, side_y(l) + std::floor((side_lh - th) * 0.5f), number, dim.r, dim.g, dim.b, 1.0f);
	}
	const int res_lines = static_cast<int>(doc_.result().size());
	const int res_first = std::max(0, static_cast<int>(res_top)), res_last = std::min(res_lines, static_cast<int>(res_top + height / res_lh) + 2);
	for (int l = res_first; l < res_last; ++l) {
		const int n = std::snprintf(number, sizeof(number), "%d", l + 1);
		const float x = left ? result_x0 + 6.0f : result_x0 + g.result_numbers - 6.0f - static_cast<float>(n) * cell;
		Rdraw_text(painter, font, size, x, res_y(l) + std::floor((res_lh - th) * 0.5f), number, dim.r, dim.g, dim.b, 1.0f);
	}
	// the panes' edges
	Rdraw_rect(painter, left ? 0.0f : width - 1.0f, 0, 1.0f, height, 0, 1, 1, 1, 0.06f);
	Rdraw_rect(painter, left ? width - 1.0f : 0.0f, 0, 1.0f, height, 0, 1, 1, 1, 0.06f);
}

bool ConflictView::gutter_event(bool left, const REvent& event) {
	if (!ours_ || !theirs_) return false;
	const Side side = left ? Side::Ours : Side::Theirs;
	LinePane* pane = left ? ours_.get() : theirs_.get();
	const Rid font = app_.code_font() != R_INVALID_ID ? app_.code_font() : Rfont_get_monospace();
	const float size = std::max(9.0f, app_.config().font_size - 1.0f);
	float w5 = 0, h = 0;
	Rfont_measure_text(font, size, "00000", &w5, &h);
	const float cell = w5 > 0 ? w5 / 5.0f : size * 0.6f;
	float x = 0, y = 0, width = 0, height = 0;
	Rwidget_get_rect(gutters_[left ? 0 : 1], &x, &y, &width, &height);
	const GutterLayout g = gutter_layout(width, cell);
	const float actions_x = left ? g.side_numbers : g.result_numbers + g.band;
	const float side_lh = pane->line_height();
	const float line = event.local_y / side_lh + pane->top();
	float res_lh = 18.0f, res_area = 0.0f;
	const float res_top = Rtext_editor_get_top_line(result_, &res_lh, &res_area);
	const float res_line = (event.local_y - res_area) / res_lh + res_top;
	for (int k = 0; k < doc_.count(); ++k) {
		const Chunk& c = doc_.chunks()[static_cast<size_t>(k)];
		// the magic wand
		const float result_x0 = left ? width - g.result_numbers : 0.0f;
		if (left && c.conflict() && doc_.simple(k) && event.local_x >= result_x0 - cell * 2.0f && event.local_x < result_x0 + 4.0f &&
			res_line >= static_cast<float>(c.result.start) && res_line < static_cast<float>(c.result.start + 1)) {
			doc_.resolve_simple(k);
			replay_changes();
			refresh();
			return true;
		}
		if (c.side(side) != State::Pending || (c.resolved() && !c.conflict()) || c.edited) continue;
		const merge3::Range& r = left ? c.ours : c.theirs;
		if (line < static_cast<float>(r.start) || line >= static_cast<float>(r.start + 1)) continue;
		if (event.local_x < actions_x || event.local_x >= actions_x + g.actions) {
			go_to(k);
			return true;
		}
		const bool first = event.local_x < actions_x + g.actions * 0.5f;
		// left: ✕ then »; right: « then ✕
		const bool do_apply = left ? !first : first;
		if (do_apply) apply(k, side);
		else ignore(k, side);
		return true;
	}
	return false;
}

void ConflictView::paint_map(bool left, RPainter* painter, float width, float height) {
	const Side side = left ? Side::Ours : Side::Theirs;
	const float total = std::max<float>(1.0f, static_cast<float>(doc_.lines(side).size()));
	Rdraw_rect(painter, 0, 0, width, height, 0, 1, 1, 1, 0.03f);
	for (const Chunk& c : doc_.chunks()) {
		if (c.resolved() || c.side(side) != State::Pending) continue;
		const merge3::Range& r = left ? c.ours : c.theirs;
		const Rgb col = kind_color(c.kind);
		const float y = static_cast<float>(r.start) / total * height;
		const float h = std::max(3.0f, static_cast<float>(r.size()) / total * height);
		Rdraw_rect(painter, 2.0f, y, width - 4.0f, h, 1.0f, col.r, col.g, col.b, 0.85f);
	}
	// where the view is
	LinePane* pane = left ? ours_.get() : theirs_.get();
	if (pane && pane->line_height() > 0.0f) {
		const float y = pane->top() / total * height;
		Rdraw_rect(painter, 0, y, width, 2.0f, 0, 1, 1, 1, 0.35f);
	}
}

bool ConflictView::handle_key(const REvent& event) {
	if (event.type != R_EVENT_KEY_DOWN) return false;
	const Ruint mods = event.modifiers;
	if (event.key == R_KEY_F7) {
		app_.commands().run((mods & R_MOD_SHIFT) ? "merge.prev" : "merge.next");
		return true;
	}
	if ((mods & kMod) && event.key == R_KEY_S) {
		save_and_stage();
		return true;
	}
	return false;
}

void ConflictView::on_result_changed(Rid, void* user_data) {
	auto* self = static_cast<ConflictView*>(user_data);
	if (self->applying_) return;
	const char* text = Rtext_editor_get_text(self->result_);
	self->doc_.sync_to(text ? text : "");
	self->refresh();
}

int ConflictView::on_result_event(Rid, const REvent* event, void* user_data) {
	auto* self = static_cast<ConflictView*>(user_data);
	if (self->handle_key(*event)) return R_TRUE;
	// it may have scrolled (wheel, keys, the bar): the sides follow after it did
	if (event->type == R_EVENT_MOUSE_WHEEL || event->type == R_EVENT_KEY_DOWN || event->type == R_EVENT_MOUSE_MOVE || event->type == R_EVENT_MOUSE_DOWN) {
		std::weak_ptr<bool> alive = self->alive_;
		post_ui([self, alive] {
			if (const auto a = alive.lock(); a && *a) self->sync_from(1);
		});
	}
	return R_FALSE;
}

// ---------------------------------------------------------------------------
//  The list of conflicted files
// ---------------------------------------------------------------------------

struct ConflictList::Row {
	ConflictList* self;
	std::string path;
	Rid check = R_INVALID_ID;
};

ConflictList::ConflictList(EditorApp& app, Git& git, ConflictView& view) : app_(app), git_(git), view_(view) {}
ConflictList::~ConflictList() = default;

bool ConflictList::visible() const { return modal_ && modal_->visible(); }

void ConflictList::build() {
	if (modal_) return;
	const Rid find = app_.widget("findwidget");
	const Rid overlay = find != R_INVALID_ID ? Rwidget_get_parent(find) : R_INVALID_ID;
	if (overlay == R_INVALID_ID) return;
	modal_ = std::make_unique<ModalPanel>(overlay, files::generic(app_.ui_dir()), "Conflicts", "git", "conflicts.content");
	const std::string xml = R"xml(<VBox Spacing="8" Slot.Padding="14,10,14,12">
		<Label Name="conflicts.title" Class="t-amber" Wrap="true">Conflicts</Label>
		<HBox Name="conflicts.header" Spacing="8" Slot.Padding="6,0,6,0">
			<Label Class="dim" Slot.Fill="1">File</Label>
			<Label Class="dim" Width="110">Yours</Label>
			<Label Class="dim" Width="110">Theirs</Label>
		</HBox>
		<ScrollBox Slot.Fill="1"><VBox Name="conflicts.list" Spacing="1"/></ScrollBox>
		<HBox Spacing="6">
			<Button Name="conflicts.yours" Style="Flat" Tooltip="Keep your version of the checked files (git checkout --ours, or delete it where you deleted it)">Accept Yours</Button>
			<Button Name="conflicts.theirs" Style="Flat" Tooltip="Take their version of the checked files">Accept Theirs</Button>
			<Spacer Slot.Fill="1"/>
			<Button Name="conflicts.merge" Style="Primary" Tooltip="The 3-way merge of the selected file (double click a file)">Merge…</Button>
		</HBox>
	</VBox>)xml";
	const Rid body = Rwidget_create_from_xml(xml.c_str(), xml.size());
	if (body == R_INVALID_ID) return;
	Rwidget_add_child(modal_->content(), body);
	Rslot_set_fill(body, 1.0f);
	list_ = find_widget(body, "conflicts.list");
	header_ = find_widget(body, "conflicts.title");
	Rbutton_set_clicked_callback(find_widget(body, "conflicts.yours"), [](Rid, void* u) { static_cast<ConflictList*>(u)->accept(true); }, this);
	Rbutton_set_clicked_callback(find_widget(body, "conflicts.theirs"), [](Rid, void* u) { static_cast<ConflictList*>(u)->accept(false); }, this);
	Rbutton_set_clicked_callback(find_widget(body, "conflicts.merge"), [](Rid, void* u) { static_cast<ConflictList*>(u)->merge_selected(); }, this);
}

void ConflictList::open() {
	build();
	if (!modal_) return;
	refresh();
	modal_->open();
}

void ConflictList::refresh() {
	if (!modal_ || list_ == R_INVALID_ID) return;
	Rwidget_clear_children(list_);
	rows_.clear();
	std::vector<const gitmodel::StatusEntry*> entries;
	for (const auto& e : git_.status().entries) {
		if (e.conflicted()) entries.push_back(&e);
	}
	const std::string line = git_.operation_line();
	set_text(header_, entries.empty() ? (line.empty() ? std::string("No conflict left.") : line) : line);
	std::erase_if(checked_, [&](const std::string& p) { return std::none_of(entries.begin(), entries.end(), [&](auto* e) { return e->path == p; }); });
	if (std::none_of(entries.begin(), entries.end(), [&](auto* e) { return e->path == focused_; }))
		focused_ = entries.empty() ? std::string() : entries.front()->path;
	for (const auto* e : entries) {
		const bool sel = e->path == focused_;
		const std::string xml = std::format(
			R"(<Button Style="Flat" Class="{}" Tooltip="{}"><HBox Spacing="8" Slot.Padding="4,2,4,2">
				<CheckBox Name="check" Slot.VAlign="Center"/>
				<Label Slot.Fill="1" Wrap="false" Slot.VAlign="Center">{}</Label>
				<Label Width="110" Class="{}" Slot.VAlign="Center">{}</Label>
				<Label Width="110" Class="{}" Slot.VAlign="Center">{}</Label>
			</HBox></Button>)",
			sel ? "active" : "", "double click: merge \xC2\xB7 " + gitmodel::conflict_kind(*e), e->path,
			e->index == 'D' ? "dim" : "t-cyan", side_status(e->index), e->worktree == 'D' ? "dim" : "t-violet", side_status(e->worktree));
		const Rid row = Rwidget_create_from_xml(xml.c_str(), xml.size());
		if (row == R_INVALID_ID) continue;
		Rwidget_add_child(list_, row);
		auto r = std::make_unique<Row>();
		r->self = this;
		r->path = e->path;
		r->check = find_widget(row, "check");
		if (std::find(checked_.begin(), checked_.end(), e->path) != checked_.end()) Rcheckbox_set_checked(r->check, R_TRUE);
		Rcheckbox_set_changed_callback(r->check, [](Rid, int checked, void* u) {
			auto* row = static_cast<Row*>(u);
			auto& list = row->self->checked_;
			std::erase(list, row->path);
			if (checked) list.push_back(row->path);
		}, r.get());
		Rbutton_set_clicked_callback(row, [](Rid, void* u) {
			auto* row = static_cast<Row*>(u);
			ConflictList* self = row->self;
			const std::string path = row->path;
			// a second click on the selected file: its merge
			if (self->focused_ == path) {
				post_ui([self] { self->merge_selected(); });
				return;
			}
			self->focused_ = path;
			post_ui([self] { self->refresh(); });
		}, r.get());
		rows_.push_back(std::move(r));
	}
}

std::vector<std::string> ConflictList::selection() const {
	if (!checked_.empty()) return checked_;
	if (!focused_.empty()) return { focused_ };
	return {};
}

void ConflictList::accept(bool yours) {
	const std::vector<std::string> paths = selection();
	if (paths.empty()) return;
	for (const std::string& path : paths) {
		const gitmodel::StatusEntry* entry = nullptr;
		for (const auto& e : git_.status().entries) {
			if (e.path == path) entry = &e;
		}
		if (!entry) continue;
		const char letter = yours ? entry->index : entry->worktree;
		if (letter == 'D') {
			git_.run_mutation({ "rm", "--quiet", "--", path }, "delete " + path);
		} else {
			git_.run({ "checkout", yours ? "--ours" : "--theirs", "--", path }, [this, path](const ProcessResult& r) {
				if (r.exit_code != 0) {
					app_.status("Cannot take that side of {}: {}", path, r.err.substr(0, r.err.find('\n')));
					return;
				}
				git_.run_mutation({ "add", "--", path }, std::string("resolve ") + path);
			});
		}
	}
	checked_.clear();
	focused_.clear();
}

void ConflictList::merge_selected() {
	const std::string path = focused_.empty() ? (checked_.empty() ? std::string() : checked_.front()) : focused_;
	if (path.empty()) return;
	if (modal_) modal_->close();
	view_.open(path);
}

} // namespace ed
