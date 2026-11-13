#include "features/find_widget.hpp"

#include "app/editor_app.hpp"
#include "editor/document_manager.hpp"
#include "features/outline.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <initializer_list>
#include <format>
#include <functional>

namespace ed {

namespace {

char lower(char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); }

std::string to_lower(std::string_view s) {
	std::string out(s);
	for (char& c : out) c = lower(c);
	return out;
}

// calls fn(line_index, line) for every line of a text
template <class Fn>
void for_each_line(std::string_view text, Fn&& fn) {
	size_t start = 0;
	int index = 0;
	for (;;) {
		const size_t end = text.find('\n', start);
		std::string_view line = text.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start);
		if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
		if (!fn(index++, line)) return;
		if (end == std::string_view::npos) return;
		start = end + 1;
	}
}

} // namespace

// ---------------------------------------------------------------------------
//  Matcher
// ---------------------------------------------------------------------------

Matcher::Matcher(std::string_view query, SearchOptions options) : options_(options) {
	if (query.empty()) return;
	if (options.regex) {
		std::string pattern(query);
		if (options.whole_word) pattern = "\\b(?:" + pattern + ")\\b";
		auto flags = std::regex::ECMAScript | std::regex::optimize;
		if (!options.match_case) flags |= std::regex::icase;
		try {
			regex_.emplace(pattern, flags);
			valid_ = true;
		} catch (const std::regex_error&) {
			bad_regex_ = true;
		}
		return;
	}
	needle_ = options.match_case ? std::string(query) : to_lower(query);
	valid_ = true;
}

bool Matcher::is_word(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || (static_cast<unsigned char>(c) & 0x80); }

bool Matcher::word_ok(std::string_view line, size_t at, size_t length) const {
	if (!options_.whole_word) return true;
	if (at > 0 && is_word(line[at - 1])) return false;
	if (at + length < line.size() && is_word(line[at + length])) return false;
	return true;
}

void Matcher::find(std::string_view line, std::vector<Hit>& hits) const {
	hits.clear();
	if (!valid_ || line.empty()) return;
	if (regex_) {
		for (std::cregex_iterator it(line.data(), line.data() + line.size(), *regex_), end; it != end; ++it) {
			const auto& m = *it;
			if (m.length(0) == 0) continue; // empty matches would select nothing
			hits.push_back({ static_cast<int>(m.position(0)), static_cast<int>(m.length(0)) });
		}
		return;
	}
	std::string folded;
	std::string_view haystack = line;
	if (!options_.match_case) {
		folded = to_lower(line);
		haystack = folded;
	}
	size_t at = 0;
	while ((at = haystack.find(needle_, at)) != std::string_view::npos) {
		if (word_ok(line, at, needle_.size())) {
			hits.push_back({ static_cast<int>(at), static_cast<int>(needle_.size()) });
			at += needle_.size();
		} else {
			at += 1;
		}
	}
}

bool Matcher::contains(std::string_view line) const {
	if (!valid_) return false;
	if (regex_) {
		std::cmatch m;
		return std::regex_search(line.data(), line.data() + line.size(), m, *regex_);
	}
	std::vector<Hit> hits;
	find(line, hits);
	return !hits.empty();
}

std::string Matcher::replacement(std::string_view matched, std::string_view replace) const {
	if (!regex_) return std::string(replace);
	std::string out;
	std::regex_replace(std::back_inserter(out), matched.begin(), matched.end(), *regex_, std::string(replace),
		std::regex_constants::format_first_only);
	return out;
}

std::string Matcher::replace_all(std::string_view text, std::string_view replace, int& count) const {
	count = 0;
	std::string out;
	out.reserve(text.size());
	std::vector<Hit> hits;
	size_t start = 0;
	for (;;) {
		const size_t end = text.find('\n', start);
		const std::string_view line = text.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start);
		find(line, hits);
		size_t copied = 0;
		for (const Hit& h : hits) {
			out.append(line.substr(copied, static_cast<size_t>(h.column) - copied));
			out += replacement(line.substr(static_cast<size_t>(h.column), static_cast<size_t>(h.length)), replace);
			copied = static_cast<size_t>(h.column + h.length);
			++count;
		}
		out.append(line.substr(copied));
		if (end == std::string_view::npos) break;
		out += '\n';
		start = end + 1;
	}
	return out;
}

// ---------------------------------------------------------------------------
//  FindWidget
// ---------------------------------------------------------------------------

const std::vector<FindWidget::Match>& FindWidget::matches(Document& doc) {
	const std::string_view text = doc.text();
	const size_t hash = std::hash<std::string_view>{}(text);
	if (cached_editor_ == doc.editor() && cached_length_ == static_cast<int>(text.size()) && cached_hash_ == hash) return matches_;
	matches_.clear();
	cached_editor_ = doc.editor();
	cached_length_ = static_cast<int>(text.size());
	cached_hash_ = hash;
	if (!matcher_.valid()) return matches_;
	std::vector<Matcher::Hit> hits;
	for_each_line(text, [&](int index, std::string_view line) {
		matcher_.find(line, hits);
		for (const auto& h : hits) matches_.push_back({ index, h.column, h.length });
		return matches_.size() < 200000; // a cap for pathological queries
	});
	return matches_;
}

void FindWidget::update_count(Document* doc, int index) {
	if (matcher_.bad_regex()) {
		set_text(count_, "bad regex");
		return;
	}
	if (!doc || query_.empty()) {
		set_text(count_, "");
		refresh_highlights();
		return;
	}
	const size_t total = matches(*doc).size();
	refresh_highlights();
	if (total == 0) set_text(count_, "No results");
	else if (index < 0) set_text(count_, std::format("{} found", total));
	else set_text(count_, std::format("{} of {}", index + 1, total));
}

void FindWidget::select_match(Document& doc, const Match& m) {
	doc.select({ m.line, m.column }, { m.line, m.column + m.length });
	doc.scroll_to_line(m.line);
}

// the index of the match exactly under the selection, -1 if none
int FindWidget::match_at_selection(Document& doc) {
	TextRange range;
	if (!doc.selection(range)) return -1;
	const auto& all = matches(doc);
	for (size_t i = 0; i < all.size(); ++i) {
		const Match& m = all[i];
		if (m.line == range.from.line && m.column == range.from.column && range.to.line == m.line && range.to.column == m.column + m.length) {
			return static_cast<int>(i);
		}
	}
	return -1;
}

void FindWidget::step(int direction) {
	Document* doc = app_.docs().current();
	if (!doc) return;
	if (!visible_ && query_.empty()) {
		show(false);
		return;
	}
	const auto& all = matches(*doc);
	if (all.empty()) {
		update_count(doc, -1);
		return;
	}
	TextRange range;
	if (!doc->selection(range)) range.from = range.to = doc->cursor();
	int index = -1;
	if (direction > 0) {
		// first match starting at or after the end of the selection
		const auto it = std::lower_bound(all.begin(), all.end(), range.to, [](const Match& m, const TextPos& p) {
			return TextPos{ m.line, m.column } < p;
		});
		index = it == all.end() ? 0 : static_cast<int>(it - all.begin());
	} else {
		// last match starting before the selection
		const auto it = std::lower_bound(all.begin(), all.end(), range.from, [](const Match& m, const TextPos& p) {
			return TextPos{ m.line, m.column } < p;
		});
		index = it == all.begin() ? static_cast<int>(all.size()) - 1 : static_cast<int>(it - all.begin()) - 1;
	}
	select_match(*doc, all[static_cast<size_t>(index)]);
	update_count(doc, index);
}

void FindWidget::on_query_changed() {
	const char* text = Rtext_input_get_text(text_);
	query_ = text ? text : "";
	matcher_ = Matcher(query_, options_);
	invalidate();
	Document* doc = app_.docs().current();
	if (!doc || !matcher_.valid()) {
		update_count(doc, -1);
		return;
	}
	// incremental: the first match from where the search started
	const auto& all = matches(*doc);
	if (all.empty()) {
		update_count(doc, -1);
		return;
	}
	const auto it = std::lower_bound(all.begin(), all.end(), origin_, [](const Match& m, const TextPos& p) {
		return TextPos{ m.line, m.column } < p;
	});
	const int index = it == all.end() ? 0 : static_cast<int>(it - all.begin());
	select_match(*doc, all[static_cast<size_t>(index)]);
	update_count(doc, index);
}

void FindWidget::replace_one() {
	Document* doc = app_.docs().current();
	if (!doc || !matcher_.valid()) return;
	const int index = match_at_selection(*doc);
	if (index < 0) {
		step(+1);
		return;
	}
	const char* with = Rtext_input_get_text(replace_);
	const std::string selected = doc->selected_text();
	doc->insert(matcher_.replacement(selected, with ? with : ""));
	invalidate();
	step(+1);
}

void FindWidget::replace_all() {
	Document* doc = app_.docs().current();
	if (!doc || !matcher_.valid()) return;
	const char* with = Rtext_input_get_text(replace_);
	int count = 0;
	const std::string result = matcher_.replace_all(doc->text(), with ? with : "", count);
	if (count == 0) {
		update_count(doc, -1);
		return;
	}
	const TextPos cursor = doc->cursor();
	// one edit: one undo step, one changed callback
	Rtext_editor_select_all(doc->editor());
	doc->insert(result);
	doc->set_cursor({ std::min(cursor.line, doc->line_count() - 1), cursor.column });
	invalidate();
	update_count(doc, -1);
	app_.status("Replaced {} occurrence{}.", count, count == 1 ? "" : "s");
}

void FindWidget::toggle(bool SearchOptions::*flag, const char*) {
	options_.*flag = !(options_.*flag);
	refresh_buttons();
	on_query_changed();
}

void FindWidget::refresh_buttons() {
	set_class(app_.widget("find.case"), "active", options_.match_case);
	set_class(app_.widget("find.word"), "active", options_.whole_word);
	set_class(app_.widget("find.regex"), "active", options_.regex);
}

void FindWidget::show(bool replace) {
	Document* doc = app_.docs().current();
	goto_visible_ = false;
	set_visible(goto_box_, false);
	visible_ = true;
	set_visible(box_, true);
	drag_find_->restore();
	set_visible(replace_row_, replace);
	if (doc) {
		TextRange range;
		const bool has_selection = doc->selection(range);
		origin_ = has_selection ? range.from : doc->cursor();
		// a selection on one line becomes the query
		if (has_selection && range.from.line == range.to.line) {
			const std::string selected = doc->selected_text();
			if (!selected.empty() && selected.size() < 200) {
				Rtext_input_set_text(text_, selected.c_str());
				query_ = selected;
			}
		}
	}
	matcher_ = Matcher(query_, options_);
	invalidate();
	update_count(doc, doc ? match_at_selection(*doc) : -1);
	Rwidget_focus(replace && !query_.empty() ? replace_ : text_);
	Rtext_input_select_all(text_);
}

void FindWidget::refresh_highlights() {
	Document* doc = visible_ ? app_.docs().current() : nullptr;
	const Rid editor = doc && !query_.empty() && matcher_.valid() ? doc->editor() : R_INVALID_ID;
	if (highlighted_editor_ != R_INVALID_ID && highlighted_editor_ != editor && Rwidget_is_valid(highlighted_editor_))
		Rtext_editor_set_highlights(highlighted_editor_, nullptr, 0, 0, 0, 0, 0);
	highlighted_editor_ = editor;
	if (editor == R_INVALID_ID) return;
	const auto& all = matches(*doc);
	// only the lines on screen are painted; the list itself is cheap (3 ints per match)
	std::vector<int> ranges;
	ranges.reserve(all.size() * 3);
	for (const Match& m : all) {
		ranges.push_back(m.line);
		ranges.push_back(m.column);
		ranges.push_back(m.column + m.length);
	}
	// amber, like the design's search results; the current match is the selection on top
	Rtext_editor_set_highlights(editor, ranges.data(), static_cast<int>(all.size()), 0.98f, 0.75f, 0.14f, 0.28f);
}

void FindWidget::hide() {
	visible_ = goto_visible_ = false;
	refresh_highlights();
	typing_timer_.cancel();
	set_visible(box_, false);
	set_visible(goto_box_, false);
	if (Document* doc = app_.docs().current()) doc->focus();
}

void FindWidget::show_goto_line() {
	set_visible(box_, false);
	visible_ = false;
	goto_visible_ = true;
	set_visible(goto_box_, true);
	drag_goto_->restore();
	if (Document* doc = app_.docs().current()) {
		const std::string hint = std::format("1 - {}", doc->line_count());
		Rtext_input_set_placeholder(goto_line_, hint.c_str());
	}
	Rtext_input_set_text(goto_line_, "");
	Rwidget_focus(goto_line_);
}

void FindWidget::goto_line(int line, int column) {
	Document* doc = app_.docs().current();
	if (!doc) return;
	line = std::clamp(line, 0, std::max(0, doc->line_count() - 1));
	column = std::clamp(column, 0, static_cast<int>(doc->line(line).size()));
	app_.outline().jump_push();
	doc->set_cursor({ line, column });
	doc->scroll_to_line(line);
	doc->focus();
}

void FindWidget::go() {
	const char* text = Rtext_input_get_text(goto_line_);
	const std::string_view s = text ? text : "";
	int line = 0, column = 1;
	const auto colon = s.find(':');
	const auto line_part = s.substr(0, colon);
	if (std::from_chars(line_part.data(), line_part.data() + line_part.size(), line).ec != std::errc() || line < 1) {
		app_.status("Not a line number: {}", s);
		return;
	}
	if (colon != std::string_view::npos) {
		const auto col_part = s.substr(colon + 1);
		std::from_chars(col_part.data(), col_part.data() + col_part.size(), column);
	}
	hide();
	goto_line(line - 1, std::max(0, column - 1));
}

void FindWidget::on_text_changed(Rid, const char*, void* user_data) {
	auto* self = static_cast<FindWidget*>(user_data);
	// one search once typing pauses, not one per key
	self->typing_timer_.start(0.12, false, [self] { self->on_query_changed(); });
}

int FindWidget::on_input_event(Rid input, const REvent* event, void* user_data) {
	auto* self = static_cast<FindWidget*>(user_data);
	if (event->type != R_EVENT_KEY_DOWN) return R_FALSE;
	if (event->key == R_KEY_ESCAPE) {
		self->hide();
		return R_TRUE;
	}
	if (input == self->text_ && event->key == R_KEY_ENTER && (event->modifiers & R_MOD_SHIFT)) {
		self->step(-1);
		return R_TRUE;
	}
	// Tab moves between the find and replace fields (Odin find bar)
	if (event->key == R_KEY_TAB && Rwidget_get_visibility(self->replace_row_) == R_VISIBLE) {
		Rwidget_focus(input == self->text_ ? self->replace_ : self->text_);
		return R_TRUE;
	}
	if (input == self->replace_ && event->key == R_KEY_ENTER && (event->modifiers & (R_MOD_CTRL | R_MOD_SUPER))) {
		self->replace_all();
		return R_TRUE;
	}
	return R_FALSE;
}

void FindWidget::init() {
	box_ = app_.widget("findwidget");
	text_ = app_.widget("find.text");
	replace_ = app_.widget("find.replace");
	replace_row_ = app_.widget("find.replace.row");
	count_ = app_.widget("find.count");
	goto_box_ = app_.widget("gotowidget");
	goto_line_ = app_.widget("goto.line");
	// the slots of workspace.xml, for a double click that puts them back
	drag_find_ = std::make_unique<Draggable>(Draggable::Kind::Overlay, box_, std::initializer_list<Rid>{ box_ },
		Draggable::Home{ R_HALIGN_RIGHT, R_VALIGN_TOP, 0.0f, 44.0f, 24.0f, 0.0f });
	drag_goto_ = std::make_unique<Draggable>(Draggable::Kind::Overlay, goto_box_, std::initializer_list<Rid>{ goto_box_ },
		Draggable::Home{ R_HALIGN_CENTER, R_VALIGN_TOP, 0.0f, 44.0f, 0.0f, 0.0f });
	Rtext_input_set_changed_callback(text_, &FindWidget::on_text_changed, this);
	for (Rid input : { text_, replace_, goto_line_ }) Rwidget_set_event_callback(input, &FindWidget::on_input_event, this);

	auto& c = app_.commands();
	c.add("find.show", "Find", "Mod+F", [this] { show(false); });
	c.add("find.show_replace", "Replace", "Mod+H", [this] { show(true); });
	c.add("find.next", "Find Next", "F3", [this] { step(+1); });
	c.add("find.prev", "Find Previous", "Shift+F3", [this] { step(-1); });
	c.add("find.replace", "Replace Next Match", "", [this] { replace_one(); });
	c.add("find.replace_all", "Replace All in File", "", [this] { replace_all(); });
	c.add("find.toggle_case", "Find: Toggle Match Case", "", [this] { toggle(&SearchOptions::match_case, "find.case"); });
	c.add("find.toggle_word", "Find: Toggle Whole Word", "", [this] { toggle(&SearchOptions::whole_word, "find.word"); });
	c.add("find.toggle_regex", "Find: Toggle Regex", "", [this] { toggle(&SearchOptions::regex, "find.regex"); });
	c.add("find.hide", "Close Find", "", [this] { hide(); });
	c.add("goto.show", "Go to Line...", "Mod+G", [this] { show_goto_line(); });
	c.add("goto.go", "Go to Line (commit)", "", [this] { go(); });
	refresh_buttons();
}

} // namespace ed
