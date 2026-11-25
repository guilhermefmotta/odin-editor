#include "git/conflict_view.hpp"
#include "app/layout.hpp"

#include "app/editor_app.hpp"
#include "core/files.hpp"
#include "core/raven.hpp"
#include "core/ui_kit.hpp"
#include "editor/document_manager.hpp"
#include "git/git.hpp"
#include "git/line_pane.hpp"

#include <algorithm>
#include <format>

namespace ed {

using merge::Side;
using merge::SideState;
using merge::Status;

namespace {

#ifdef __APPLE__
constexpr Ruint kMod = R_MOD_SUPER;
#else
constexpr Ruint kMod = R_MOD_CTRL;
#endif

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

// (line, column) of a byte offset
void position_of(std::string_view text, size_t pos, int& line, int& column) {
	pos = std::min(pos, text.size());
	line = 0;
	size_t start = 0;
	for (size_t i = text.find('\n'); i != std::string_view::npos && i < pos; i = text.find('\n', i + 1)) {
		++line;
		start = i + 1;
	}
	column = static_cast<int>(pos - start);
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

size_t index(Side side) { return static_cast<size_t>(side); }

} // namespace

ConflictView::ConflictView(EditorApp& app, Git& git) : app_(app), git_(git) {}

ConflictView::~ConflictView() {
	if (result_ != R_INVALID_ID && Ris_initialized() && Rwidget_is_valid(result_)) {
		Rtext_editor_set_changed_callback(result_, nullptr, nullptr);
		Rwidget_set_event_callback(result_, nullptr, nullptr);
	}
}

void ConflictView::init() {
	auto& c = app_.commands();
	auto open = [this] { return open_in_front(); };
	c.add("merge.next", "Merge: Next Conflict", "", [this] {
		const int next = doc_.next_unresolved(current_, 1);
		if (next >= 0) go_to(next, true);
		else if (doc_.count() > 0) go_to((current_ + 1) % doc_.count(), true);
	}, open);
	c.add("merge.prev", "Merge: Previous Conflict", "", [this] {
		const int prev = doc_.next_unresolved(current_, -1);
		if (prev >= 0) go_to(prev, true);
		else if (doc_.count() > 0) go_to((current_ + doc_.count() - 1) % doc_.count(), true);
	}, open);
	c.add("merge.accept_ours", "Merge: Take Ours", "", [this] { decide(current_, Side::Ours, true); }, open);
	c.add("merge.accept_theirs", "Merge: Take Theirs", "", [this] { decide(current_, Side::Theirs, true); }, open);
	c.add("merge.accept_both", "Merge: Take Both (Ours, then Theirs)", "", [this] { take_both(current_); }, open);
	c.add("merge.ignore_ours", "Merge: Ignore Ours", "", [this] { decide(current_, Side::Ours, false); }, open);
	c.add("merge.ignore_theirs", "Merge: Ignore Theirs", "", [this] { decide(current_, Side::Theirs, false); }, open);
	c.add("merge.accept_all_ours", "Merge: Take Ours for All Conflicts", "", [this] {
		const int n = doc_.accept_all(Side::Ours);
		replay_changes();
		refresh_state();
		app_.status("Took ours for {} conflict(s).", n);
	}, open);
	c.add("merge.accept_all_theirs", "Merge: Take Theirs for All Conflicts", "", [this] {
		const int n = doc_.accept_all(Side::Theirs);
		replay_changes();
		refresh_state();
		app_.status("Took theirs for {} conflict(s).", n);
	}, open);
	c.add("merge.save", "Merge: Save Result and Stage", "", [this] { save_and_stage(); }, open);
	c.add("merge.use_ours_file", "Merge: Use Our Whole File", "", [this] { use_file(Side::Ours); }, open);
	c.add("merge.use_theirs_file", "Merge: Use Their Whole File", "", [this] { use_file(Side::Theirs); }, open);
}

bool ConflictView::open_in_front() const { return root_ != R_INVALID_ID && Rwidget_is_valid(root_); }

bool ConflictView::build() {
	if (open_in_front()) return true;
	ours_.reset();
	theirs_.reset();
	const std::string xml = files::generic(app_.ui_dir() / "panels" / "git_conflicts.xml");
	root_ = Rwidget_create_from_xml_file(xml.c_str());
	if (root_ == R_INVALID_ID) return false;
	title_ = find_widget(root_, "conflict.title");
	progress_ = find_widget(root_, "conflict.progress");
	position_ = find_widget(root_, "conflict.position");
	ours_label_ = find_widget(root_, "conflict.ours.label");
	theirs_label_ = find_widget(root_, "conflict.theirs.label");
	result_ = find_widget(root_, "conflict.result");

	const Rid font = app_.code_font() != R_INVALID_ID ? app_.code_font() : Rfont_get_monospace();
	const float size = app_.config().font_size;
	Rtext_editor_set_font(result_, font, size);
	Rtext_editor_set_tab_size(result_, app_.config().tab_size);
	Rtext_editor_set_changed_callback(result_, &ConflictView::on_result_changed, this);
	Rwidget_set_event_callback(result_, &ConflictView::on_result_event, this);

	for (Side side : { Side::Ours, Side::Theirs }) {
		auto pane = std::make_unique<LinePane>(font, size);
		pane->set_gutters(1);
		pane->set_action_column(true);
		const Rid host = find_widget(root_, side == Side::Ours ? "conflict.ours.host" : "conflict.theirs.host");
		Rwidget_add_child(host, pane->widget());
		Rslot_set_fill(pane->widget(), 1.0f);
		LinePane* p = pane.get();
		pane->on_action = [this, p, side](int row, int action) {
			const int conflict = p->rows()[static_cast<size_t>(row)].tag;
			if (conflict >= 0) decide(conflict, side, action == 0);
		};
		pane->on_activate = [this, p, side](int row) {
			const int conflict = p->rows()[static_cast<size_t>(row)].tag;
			if (conflict >= 0) decide(conflict, side, true);
		};
		pane->on_cursor = [this, p] {
			if (p->rows().empty()) return;
			const int conflict = p->rows()[static_cast<size_t>(p->cursor())].tag;
			if (conflict >= 0 && conflict != current_) {
				current_ = conflict;
				refresh_state();
			}
		};
		pane->on_scroll = [this, side] { sync_scroll(side); };
		pane->on_key = [this](const REvent& event) { return handle_key(event); };
		(side == Side::Ours ? ours_ : theirs_) = std::move(pane);
	}
	const DocumentManager& docs = app_.docs();
	Rtab_view_add_tab(docs.pane(docs.active_pane()).tabs, "Merge", root_);
	return true;
}

void ConflictView::open(const std::string& path) {
	std::string content;
	if (!files::read(git_.absolute(path), content)) content.clear(); // deleted on our side: the result starts empty
	if (!build()) return;
	const std::string title = "Merge · " + fs::path(path).filename().string();
	for (int i = 0; i < DocumentManager::kPanes; ++i) {
		const Rid tabs = app_.docs().pane(i).tabs;
		if (Rtab_view_find_tab(tabs, root_) < 0) continue;
		Rtab_view_set_tab_title(tabs, root_, title.c_str());
		Rtab_view_show_tab(tabs, root_);
	}
	load(path, std::move(content));
}

void ConflictView::load(const std::string& path, std::string content) {
	path_ = path;
	crlf_ = content.find("\r\n") != std::string::npos;
	applying_ = true;
	Rtext_editor_set_text(result_, content.c_str());
	applying_ = false;
	const char* text = Rtext_editor_get_text(result_);
	doc_.init(text ? std::string(text) : std::string());
	if (const char* language = Rlanguage_for_file(path.c_str())) Rtext_editor_set_language(result_, language);
	set_text(title_, path);

	blobs_ = doc_.count() == 0;
	// the sides named after the branches: in a rebase "ours" is the branch rebased onto, "theirs"
	// the commit being replayed (git's own naming, upside down for most people)
	const gitmodel::Operation& op = git_.operation();
	const std::string branch = git_.branch().empty() || git_.branch() == "(detached)" ? std::string("HEAD") : git_.branch();
	std::string ours_name = "HEAD \xC2\xB7 " + branch, theirs_name = op.incoming;
	if (op.kind == gitmodel::Operation::Kind::Rebase) {
		ours_name = (op.incoming.empty() ? std::string("upstream") : op.incoming) + " (rebased onto)";
		theirs_name = (op.head_name.empty() ? std::string("your commit") : op.head_name) + " (being replayed)";
	}
	kind_.clear();
	for (const auto& e : git_.status().entries) {
		if (e.path == path) kind_ = gitmodel::conflict_kind(e);
	}
	if (!blobs_) {
		const merge::Conflict& first = doc_.conflict(0);
		if (theirs_name.empty()) theirs_name = first.label[1].empty() ? std::string("incoming") : first.label[1];
		set_text(ours_label_, "Ours \xC2\xB7 " + ours_name);
		set_text(theirs_label_, "Theirs \xC2\xB7 " + theirs_name);
		fill_side(Side::Ours, doc_.side_text(Side::Ours), false);
		fill_side(Side::Theirs, doc_.side_text(Side::Theirs), false);
		current_ = std::max(0, doc_.next_unresolved(-1, 1));
		refresh_state();
		go_to(current_, true);
		return;
	}
	// no markers (deleted on one side, binary...): the sides are the stage blobs :2 and :3
	set_text(ours_label_, "Ours \xC2\xB7 " + ours_name);
	set_text(theirs_label_, "Theirs \xC2\xB7 " + (theirs_name.empty() ? std::string("incoming") : theirs_name));
	fill_side(Side::Ours, "…", true);
	fill_side(Side::Theirs, "…", true);
	refresh_state();
	std::weak_ptr<bool> alive = alive_;
	for (Side side : { Side::Ours, Side::Theirs }) {
		const std::string spec = std::format(":{}:{}", side == Side::Ours ? 2 : 3, path);
		git_.run({ "show", spec }, [this, alive, side, path](const ProcessResult& r) {
			if (alive.expired() || path != path_ || !open_in_front()) return;
			fill_side(side, r.exit_code == 0 ? r.out : std::string(), true);
		});
	}
	Rwidget_focus(result_);
}

void ConflictView::fill_side(Side side, const std::string& text, bool from_blob) {
	LinePane* pane = side == Side::Ours ? ours_.get() : theirs_.get();
	std::vector<LinePane::Row> rows;
	size_t start = 0;
	int number = 1;
	// syntax colors of the file's language
	const char* language = Rlanguage_for_file(path_.c_str());
	const uint8_t lang = language ? pane->language_id(language) : 0;
	while (start <= text.size()) {
		size_t end = text.find('\n', start);
		if (end == std::string::npos) end = text.size();
		LinePane::Row row;
		row.text = expand_tabs(std::string_view(text).substr(start, end - start));
		row.new_no = number++;
		row.lang = lang;
		rows.push_back(std::move(row));
		if (end == text.size()) break;
		start = end + 1;
	}
	if (from_blob && text.empty()) {
		rows.assign(1, {});
		rows[0].text = "(this side has no such file: deleted, or not in the merge)";
		rows[0].tint = LinePane::Tint::Muted;
	}
	if (!from_blob) {
		for (int i = 0; i < doc_.count(); ++i) {
			const merge::Conflict& c = doc_.conflict(i);
			for (int k = 0; k < c.lines[index(side)]; ++k) {
				const size_t row = static_cast<size_t>(c.start[index(side)] + k);
				if (row < rows.size()) rows[row].tag = i;
			}
		}
	}
	pane->set_rows(std::move(rows), false);
}

void ConflictView::refresh_state() {
	if (!open_in_front()) return;
	for (Side side : { Side::Ours, Side::Theirs }) {
		LinePane* pane = side == Side::Ours ? ours_.get() : theirs_.get();
		if (blobs_) continue;
		auto& rows = pane->edit_rows();
		for (auto& row : rows) {
			row.actions.clear();
			if (row.tag >= 0) row.tint = LinePane::Tint::None;
		}
		for (int i = 0; i < doc_.count(); ++i) {
			const merge::Conflict& c = doc_.conflict(i);
			const SideState state = doc_.side_state(i, side);
			const bool unresolved = doc_.status(i) == Status::Unresolved;
			LinePane::Tint tint = side == Side::Ours ? LinePane::Tint::Ours : LinePane::Tint::Theirs;
			if (state == SideState::Applied) tint = LinePane::Tint::Resolved;
			else if (state == SideState::Ignored || !unresolved) tint = LinePane::Tint::Muted;
			const int first = c.start[index(side)];
			for (int k = 0; k < c.lines[index(side)]; ++k) {
				if (static_cast<size_t>(first + k) < rows.size()) rows[static_cast<size_t>(first + k)].tint = tint;
			}
			if (state == SideState::Pending && !rows.empty()) {
				const size_t at = static_cast<size_t>(std::min(first, static_cast<int>(rows.size()) - 1));
				rows[at].actions = side == Side::Ours ? "»×" : "«×";
				if (rows[at].tag < 0) rows[at].tag = i; // an empty side: the line after it carries the buttons
			}
		}
		pane->redraw();
	}

	// the markers left in the result
	Rtext_editor_clear_markers(result_);
	for (int i = 0; i < doc_.count(); ++i) {
		if (doc_.status(i) != Status::Unresolved) continue;
		const merge::Block b = doc_.block(i);
		int line = doc_.line_of(b.from);
		std::string_view block = doc_.block_text(i);
		while (!block.empty()) {
			const size_t nl = block.find('\n');
			const std::string_view l = block.substr(0, nl);
			if (l.starts_with("<<<<<<<") || l.starts_with("=======") || l.starts_with(">>>>>>>") || l.starts_with("|||||||")) {
				Rtext_editor_add_marker(result_, line, 0, -1, i == current_ ? R_MARKER_ERROR : R_MARKER_WARNING,
					std::format("conflict {} of {}: Alt+Left ours, Alt+Right theirs, Alt+Down both", i + 1, doc_.count()).c_str());
			}
			if (nl == std::string_view::npos) break;
			block.remove_prefix(nl + 1);
			++line;
		}
	}

	const int resolved = doc_.resolved_count();
	if (blobs_) {
		// what kind of conflict, and what each whole-file button does for it
		set_text(progress_, kind_.empty() ? std::string("no conflict markers") : kind_);
		const char* hint = kind_ == "deleted by us" ? "our side deleted it: Use Theirs File keeps their version, Use Ours File deletes it"
			: kind_ == "deleted by them" ? "their side deleted it: Use Ours File keeps our version, Use Theirs File deletes it"
			: kind_ == "both deleted" ? "both sides deleted it: Use Ours File removes it"
										: "take a whole side, or edit the result and save";
		set_text(position_, hint);
	} else {
		set_text(progress_, std::format("{} / {} resolved", resolved, doc_.count()));
		const char* states[] = { "unresolved", "ours", "theirs", "both", "edited" };
		set_text(position_, std::format("conflict {} of {} · {}", current_ + 1, doc_.count(), states[static_cast<int>(doc_.status(current_))]));
	}
	set_class(progress_, "t-emerald", !blobs_ && resolved == doc_.count());
	set_class(progress_, "t-amber", blobs_ || resolved != doc_.count());
}

void ConflictView::replay_changes() {
	const std::vector<merge::Change> changes = doc_.take_changes();
	if (changes.empty()) return;
	const char* now = Rtext_editor_get_text(result_);
	std::string mirror = now ? now : "";
	applying_ = true;
	for (const merge::Change& change : changes) {
		int l1 = 0, c1 = 0, l2 = 0, c2 = 0;
		position_of(mirror, change.from, l1, c1);
		position_of(mirror, change.to, l2, c2);
		Rtext_editor_select(result_, l1, c1, l2, c2);
		Rtext_editor_insert_text(result_, change.insert.c_str());
		mirror.replace(std::min(change.from, mirror.size()), change.to - change.from, change.insert);
	}
	applying_ = false;
	// the editor is the truth (it may differ on line ends): the model follows it
	if (const char* after = Rtext_editor_get_text(result_); after && doc_.text() != after) doc_.sync_to(after);
}

void ConflictView::go_to(int i, bool focus_result) {
	if (blobs_ || i < 0 || i >= doc_.count()) return;
	current_ = i;
	const merge::Conflict& c = doc_.conflict(i);
	ours_->set_cursor(c.start[0]);
	ours_->reveal(c.start[0], 0.3f);
	theirs_->set_cursor(c.start[1]);
	theirs_->reveal(c.start[1], 0.3f);
	current_ = i; // (set_cursor of an empty side may have moved it)
	const int line = doc_.line_of(doc_.block(i).from);
	Rtext_editor_set_cursor(result_, line, 0);
	Rtext_editor_scroll_to_line(result_, line);
	if (focus_result) Rwidget_focus(result_);
	refresh_state();
}

void ConflictView::decide(int i, Side side, bool accept) {
	if (blobs_ || i < 0 || i >= doc_.count()) return;
	if (!doc_.handle_side(i, side, accept)) {
		app_.status("That side of conflict {} was already {}.", i + 1,
			doc_.side_state(i, side) == SideState::Applied ? "taken" : "ignored");
		return;
	}
	replay_changes();
	refresh_state();
	if (doc_.status(i) == Status::Unresolved) {
		go_to(i, false);
		return;
	}
	const int next = doc_.next_unresolved(i, 1);
	if (next >= 0) go_to(next, false);
	else app_.status("All {} conflicts resolved: Save & Stage (Mod+S) writes the file.", doc_.count());
}

void ConflictView::take_both(int i) {
	if (blobs_ || i < 0 || i >= doc_.count()) return;
	doc_.handle_side(i, Side::Ours, true);
	doc_.handle_side(i, Side::Theirs, true);
	replay_changes();
	refresh_state();
	const int next = doc_.next_unresolved(i, 1);
	if (next >= 0) go_to(next, false);
}

void ConflictView::save_and_stage() {
	if (!open_in_front()) return;
	const char* now = Rtext_editor_get_text(result_);
	const std::string text = now ? now : "";
	if (!blobs_ && !doc_.all_resolved()) {
		app_.status("{} conflict(s) left: take a side (Alt+Left / Alt+Right) or edit them out.", doc_.count() - doc_.resolved_count());
		go_to(std::max(0, doc_.next_unresolved(current_, 1)), true);
		return;
	}
	if (merge::has_markers(text)) {
		app_.status("The result still has conflict markers (<<<<<<< / >>>>>>>).");
		return;
	}
	const fs::path file = git_.absolute(path_);
	if (!files::write(file, crlf_ ? with_crlf(text) : text)) {
		app_.status("Cannot write {}", path_);
		return;
	}
	if (Document* doc = app_.docs().find_path(file); doc && !doc->modified()) app_.docs().reload_from_disk(*doc);
	git_.stage({ path_ });
	app_.status("{}: resolved and staged.", path_);
	const std::string done = path_;
	Rwidget_destroy(root_);
	root_ = R_INVALID_ID;
	// on to the next conflicted file, if any; none left: Git Studio, to continue
	const std::string next = git_.next_conflict(done);
	if (!next.empty()) {
		open(next);
		return;
	}
	const gitmodel::Operation& op = git_.operation();
	app_.status("Every conflict is resolved: {} can go on (Git Studio › Continue).", op.active() ? gitmodel::operation_verb(op.kind) : "the merge");
	app_.layout().open_panel(ToolPanel::Git);
}

void ConflictView::use_file(Side side) {
	if (!open_in_front()) return;
	const char* name = side == Side::Ours ? "ours" : "theirs";
	if (!confirm(app_.window(), "Use a whole side", std::format("Replace {} with the {} version and stage it?", path_, name))) return;
	const std::string path = path_;
	std::weak_ptr<bool> alive = alive_;
	auto finish = [this, alive, path, name](const ProcessResult& r) {
		if (alive.expired()) return;
		if (!r.started || r.exit_code != 0) {
			const std::string error = r.err.substr(0, r.err.find('\n'));
			app_.status("Cannot take {}: {}", name, error);
			return;
		}
		app_.docs().reload_changed();
		app_.status("{}: took {} and staged.", path, name);
		if (open_in_front() && path_ == path) {
			Rwidget_destroy(root_);
			root_ = R_INVALID_ID;
		}
		git_.refresh();
	};
	// a side that deleted the file: taking it removes the file
	const LinePane* pane = side == Side::Ours ? ours_.get() : theirs_.get();
	const bool deleted = blobs_ && pane->rows().size() == 1 && pane->rows()[0].tint == LinePane::Tint::Muted;
	if (deleted) {
		git_.run({ "rm", "--quiet", "--", path }, finish);
		return;
	}
	git_.run({ "checkout", side == Side::Ours ? "--ours" : "--theirs", "--", path }, [this, alive, path, finish](const ProcessResult& r) {
		if (alive.expired()) return;
		if (!r.started || r.exit_code != 0) {
			finish(r);
			return;
		}
		git_.run({ "add", "--", path }, finish);
	});
}

float ConflictView::map_line(float line, Side from, Side to) const {
	const size_t a = index(from), b = index(to);
	float end_a = 0.0f, end_b = 0.0f;
	for (int i = 0; i < doc_.count(); ++i) {
		const merge::Conflict& c = doc_.conflict(i);
		const float sa = static_cast<float>(c.start[a]), la = static_cast<float>(c.lines[a]);
		const float sb = static_cast<float>(c.start[b]), lb = static_cast<float>(c.lines[b]);
		if (line < sa) return end_b + (line - end_a);
		if (line < sa + la) return sb + (line - sa) * (la > 0.0f ? lb / la : 0.0f);
		end_a = sa + la;
		end_b = sb + lb;
	}
	return end_b + (line - end_a);
}

void ConflictView::sync_scroll(Side from) {
	if (syncing_ || blobs_) return;
	syncing_ = true;
	LinePane* source = from == Side::Ours ? ours_.get() : theirs_.get();
	LinePane* target = from == Side::Ours ? theirs_.get() : ours_.get();
	target->set_top(map_line(source->top(), from, from == Side::Ours ? Side::Theirs : Side::Ours));
	syncing_ = false;
}

bool ConflictView::handle_key(const REvent& event) {
	if (event.type != R_EVENT_KEY_DOWN) return false;
	const Ruint mods = event.modifiers;
	if (event.key == R_KEY_F7) {
		app_.commands().run((mods & R_MOD_SHIFT) ? "merge.prev" : "merge.next");
		return true;
	}
	if ((mods & R_MOD_ALT) && !(mods & (kMod | R_MOD_SHIFT))) {
		switch (event.key) {
		case R_KEY_LEFT: decide(current_, Side::Ours, true); return true;
		case R_KEY_RIGHT: decide(current_, Side::Theirs, true); return true;
		case R_KEY_DOWN: take_both(current_); return true;
		default: break;
		}
	}
	if ((mods & kMod) && event.key == R_KEY_S) {
		save_and_stage();
		return true;
	}
	return false;
}

void ConflictView::on_result_changed(Rid editor, void* user_data) {
	auto* self = static_cast<ConflictView*>(user_data);
	if (self->applying_) return;
	const char* text = Rtext_editor_get_text(editor);
	self->doc_.sync_to(text ? text : "");
	self->refresh_state();
}

int ConflictView::on_result_event(Rid, const REvent* event, void* user_data) {
	return static_cast<ConflictView*>(user_data)->handle_key(*event) ? R_TRUE : R_FALSE;
}

} // namespace ed
