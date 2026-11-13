// Emacs keymap layer (port of emacs.odin). Ctrl is Control on every
// platform (on macOS Command stays for the window's shortcuts), Meta is Alt.
// Typing goes to the editor; the layer takes the Control / Meta chords.
#include "editor/keymap.hpp"

#include "app/editor_app.hpp"
#include "editor/document.hpp"

#include <algorithm>
#include <cctype>
#include <climits>
#include <deque>
#include <string>
#include <string_view>

namespace ed {

namespace {

bool continuation(char c) { return (static_cast<unsigned char>(c) & 0xC0) == 0x80; }

int next_col(std::string_view s, int col) {
	if (col >= static_cast<int>(s.size())) return static_cast<int>(s.size());
	++col;
	while (col < static_cast<int>(s.size()) && continuation(s[static_cast<size_t>(col)])) ++col;
	return col;
}

int prev_col(std::string_view s, int col) {
	if (col <= 0) return 0;
	--col;
	while (col > 0 && continuation(s[static_cast<size_t>(col)])) --col;
	return col;
}

bool word_char(char c) {
	const auto u = static_cast<unsigned char>(c);
	return u >= 0x80 || std::isalnum(u) || c == '_';
}

class EmacsLayer final : public KeymapLayer {
public:
	explicit EmacsLayer(EditorApp& app) : app_(app) {}

	void reset() override {
		mark_active_ = false;
		cx_ = false;
		prefix_ = 0;
		prefix_typing_ = false;
		last_kill_ = last_yank_ = false;
		swallow_text_ = false;
	}

	std::string label() const override { return cx_ ? "EMACS C-x" : mark_active_ ? "EMACS mark" : "EMACS"; }

	bool handle(Document& doc, const REvent& event) override {
		if (event.type == R_EVENT_TEXT) {
			// the character of a chord we took (Alt+F types "ƒ" on macOS)
			if (swallow_text_) {
				swallow_text_ = false;
				return true;
			}
			// digits after C-u
			if (prefix_typing_ && event.codepoint >= '0' && event.codepoint <= '9') {
				prefix_ = (prefix_ == 4 && !prefix_digits_ ? 0 : prefix_) * 10 + static_cast<int>(event.codepoint - '0');
				prefix_digits_ = true;
				return true;
			}
			prefix_typing_ = false;
			// typing replaces nothing special; a prefix repeats the character
			if (prefix_ > 1 && event.codepoint >= 0x20) {
				std::string ch = utf8(event.codepoint), out;
				for (int k = 0; k < std::min(prefix_, 10000); ++k) out += ch;
				prefix_ = 0;
				doc.insert(out);
				return true;
			}
			prefix_ = 0;
			if (mark_active_) set_mark(doc, false);
			last_kill_ = last_yank_ = false;
			return false;
		}
		if (event.type != R_EVENT_KEY_DOWN) return false;
		// the text of a chord comes right after its key: any new key ends that window
		swallow_text_ = false;
		const RKey key = event.key;
		if (key == R_KEY_LEFT_SHIFT || key == R_KEY_RIGHT_SHIFT || key == R_KEY_LEFT_CTRL || key == R_KEY_RIGHT_CTRL ||
			key == R_KEY_LEFT_ALT || key == R_KEY_RIGHT_ALT || key == R_KEY_LEFT_SUPER || key == R_KEY_RIGHT_SUPER) return false;
		const Ruint mods = event.modifiers;
		const bool ctrl = (mods & R_MOD_CTRL) != 0;
		const bool meta = (mods & R_MOD_ALT) != 0;
		const bool shift = (mods & R_MOD_SHIFT) != 0;
		if (mods & R_MOD_SUPER) return false; // Command shortcuts of macOS

		if (cx_) {
			cx_ = false;
			const bool taken = prefix_x(key, ctrl);
			swallow_text_ = taken && !ctrl;
			app_.refresh_chrome();
			return taken;
		}
		if (!ctrl && !meta) {
			// arrows extend the region while the mark is set
			if (mark_active_ && (key == R_KEY_LEFT || key == R_KEY_RIGHT || key == R_KEY_UP || key == R_KEY_DOWN || key == R_KEY_HOME || key == R_KEY_END)) {
				TextPos p = point(doc);
				const std::string_view s = doc.line(p.line);
				if (key == R_KEY_LEFT) p.column = prev_col(s, p.column);
				else if (key == R_KEY_RIGHT) p.column = next_col(s, p.column);
				else if (key == R_KEY_HOME) p.column = 0;
				else if (key == R_KEY_END) p.column = static_cast<int>(s.size());
				else return move_vertical(doc, key == R_KEY_UP ? -1 : 1);
				move_to(doc, p);
				return true;
			}
			if (key == R_KEY_ESCAPE) return false;
			last_kill_ = last_yank_ = false;
			return false;
		}
		const bool taken = ctrl && !meta ? control(doc, key, shift) : meta && !ctrl ? meta_key(doc, key, shift) : false;
		if (taken) swallow_text_ = true;
		return taken;
	}

private:
	static std::string utf8(char32_t cp) {
		std::string out;
		if (cp < 0x80) out += static_cast<char>(cp);
		else if (cp < 0x800) {
			out += static_cast<char>(0xC0 | (cp >> 6));
			out += static_cast<char>(0x80 | (cp & 0x3F));
		} else if (cp < 0x10000) {
			out += static_cast<char>(0xE0 | (cp >> 12));
			out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
			out += static_cast<char>(0x80 | (cp & 0x3F));
		} else {
			out += static_cast<char>(0xF0 | (cp >> 18));
			out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
			out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
			out += static_cast<char>(0x80 | (cp & 0x3F));
		}
		return out;
	}

	// the times a command repeats: C-u alone is 4, C-u C-u 16, C-u 12 is 12
	int take_count() {
		const int n = prefix_ > 0 ? prefix_ : 1;
		prefix_ = 0;
		prefix_typing_ = false;
		prefix_digits_ = false;
		return n;
	}

	// point: the caret (the second end of the selection while the mark is set)
	static TextPos point(Document& doc) { return doc.cursor(); }

	void move_to(Document& doc, TextPos p) {
		if (mark_active_) doc.select(mark_, p);
		else doc.set_cursor(p);
		doc.scroll_to_line(p.line);
		if (!vertical_) goal_col_ = p.column;
	}

	void set_mark(Document& doc, bool active) {
		mark_active_ = active;
		if (active) mark_ = point(doc);
		else doc.set_cursor(point(doc));
		app_.refresh_chrome();
	}

	bool move_vertical(Document& doc, int lines) {
		TextPos p = point(doc);
		if (!vertical_mode_) goal_col_ = p.column;
		p.line = std::clamp(p.line + lines, 0, doc.line_count() - 1);
		const std::string_view s = doc.line(p.line);
		p.column = std::min(goal_col_, static_cast<int>(s.size()));
		while (p.column > 0 && p.column < static_cast<int>(s.size()) && continuation(s[static_cast<size_t>(p.column)])) --p.column;
		vertical_ = true;
		move_to(doc, p);
		vertical_ = false;
		vertical_mode_ = true;
		return true;
	}

	TextPos word_forward(Document& doc, TextPos p) const {
		for (;;) {
			const std::string_view s = doc.line(p.line);
			// skip non-word characters, across lines
			while (p.column < static_cast<int>(s.size()) && !word_char(s[static_cast<size_t>(p.column)])) p.column = next_col(s, p.column);
			if (p.column < static_cast<int>(s.size())) {
				while (p.column < static_cast<int>(s.size()) && word_char(s[static_cast<size_t>(p.column)])) p.column = next_col(s, p.column);
				return p;
			}
			if (p.line + 1 >= doc.line_count()) return p;
			p = { p.line + 1, 0 };
		}
	}

	TextPos word_backward(Document& doc, TextPos p) const {
		for (;;) {
			const std::string_view s = doc.line(p.line);
			while (p.column > 0 && !word_char(s[static_cast<size_t>(prev_col(s, p.column))])) p.column = prev_col(s, p.column);
			if (p.column > 0) {
				while (p.column > 0 && word_char(s[static_cast<size_t>(prev_col(s, p.column))])) p.column = prev_col(s, p.column);
				return p;
			}
			if (p.line == 0) return p;
			p = { p.line - 1, static_cast<int>(doc.line(p.line - 1).size()) };
		}
	}

	// ---- kill ring ----

	void kill_push(std::string text, bool append) {
		if (append && !ring_.empty()) ring_.front() += text;
		else {
			ring_.push_front(std::move(text));
			if (ring_.size() > 30) ring_.pop_back();
		}
		Rclipboard_set_text(ring_.front().c_str());
	}

	std::string region_text(Document& doc) const { return doc.selected_text(); }

	void kill_line(Document& doc, int count) {
		const TextPos p = point(doc);
		TextPos end = p;
		for (int k = 0; k < count; ++k) {
			const std::string_view s = doc.line(end.line);
			if (end.column < static_cast<int>(s.size())) {
				// the rest of the line, or the newline when only blanks are left
				const std::string_view rest = s.substr(static_cast<size_t>(end.column));
				if (rest.find_first_not_of(" \t") == std::string_view::npos && end.line + 1 < doc.line_count()) end = { end.line + 1, 0 };
				else end.column = static_cast<int>(s.size());
			} else if (end.line + 1 < doc.line_count()) {
				end = { end.line + 1, 0 };
			}
		}
		if (end == p) return;
		doc.select(p, end);
		kill_push(doc.selected_text(), last_kill_);
		doc.insert("");
		last_kill_ = true;
	}

	void kill_region(Document& doc, bool copy) {
		TextRange r;
		if (!doc.selection(r)) {
			app_.status("The mark is not set now, so there is no region");
			return;
		}
		kill_push(region_text(doc), last_kill_ && !copy);
		if (copy) doc.set_cursor(point(doc));
		else doc.insert("");
		mark_active_ = false;
		last_kill_ = !copy;
		app_.refresh_chrome();
	}

	void yank(Document& doc) {
		std::string text;
		if (const char* clip = Rclipboard_get_text(); clip && *clip && (ring_.empty() || ring_.front() != clip)) {
			// something copied in another program: it joins the ring
			ring_.push_front(clip);
		}
		if (ring_.empty()) return;
		yank_index_ = 0;
		yank_start_ = point(doc);
		doc.insert(ring_.front());
		last_yank_ = true;
	}

	void yank_pop(Document& doc) {
		if (!last_yank_ || ring_.size() < 2) {
			app_.status("Previous command was not a yank");
			return;
		}
		yank_index_ = (yank_index_ + 1) % ring_.size();
		doc.select(yank_start_, point(doc));
		doc.insert(ring_[yank_index_]);
		last_yank_ = true;
	}

	// ---- chords ----

	bool control(Document& doc, RKey key, bool shift) {
		const bool was_kill = last_kill_, was_yank = last_yank_;
		last_kill_ = last_yank_ = false;
		if (key != R_KEY_N && key != R_KEY_P) vertical_mode_ = false;
		switch (key) {
		case R_KEY_U:
			// C-u: 4, C-u C-u: 16, then digits
			prefix_ = prefix_ ? prefix_ * 4 : 4;
			prefix_typing_ = true;
			prefix_digits_ = false;
			return true;
		case R_KEY_G:
			prefix_ = 0;
			prefix_typing_ = false;
			if (mark_active_) set_mark(doc, false);
			app_.status("Quit");
			return true;
		case R_KEY_X:
			cx_ = true;
			app_.refresh_chrome();
			return true;
		case R_KEY_SPACE:
			set_mark(doc, true);
			app_.status("Mark set");
			return true;
		case R_KEY_F: return repeat(doc, [&](TextPos p) { return TextPos{ p.line, next_col(doc.line(p.line), p.column) }; }, true);
		case R_KEY_B: return repeat(doc, [&](TextPos p) { return TextPos{ p.line, prev_col(doc.line(p.line), p.column) }; }, false);
		case R_KEY_N: return move_vertical(doc, take_count());
		case R_KEY_P: return move_vertical(doc, -take_count());
		case R_KEY_A: {
			take_count();
			const TextPos p = point(doc);
			move_to(doc, { p.line, 0 });
			return true;
		}
		case R_KEY_E: {
			take_count();
			const TextPos p = point(doc);
			move_to(doc, { p.line, static_cast<int>(doc.line(p.line).size()) });
			return true;
		}
		case R_KEY_V: return move_vertical(doc, 20 * take_count());
		case R_KEY_D:
		case R_KEY_H: {
			const int n = take_count();
			const TextPos p = point(doc);
			TextPos q = p;
			for (int k = 0; k < n; ++k) {
				const std::string_view s = doc.line(q.line);
				if (key == R_KEY_D) {
					if (q.column < static_cast<int>(s.size())) q.column = next_col(s, q.column);
					else if (q.line + 1 < doc.line_count()) q = { q.line + 1, 0 };
				} else {
					if (q.column > 0) q.column = prev_col(s, q.column);
					else if (q.line > 0) q = { q.line - 1, static_cast<int>(doc.line(q.line - 1).size()) };
				}
			}
			if (!(q == p)) doc.replace(key == R_KEY_D ? TextRange{ p, q } : TextRange{ q, p }, "");
			mark_active_ = false;
			return true;
		}
		case R_KEY_K:
			last_kill_ = was_kill;
			kill_line(doc, take_count());
			return true;
		case R_KEY_W:
			last_kill_ = was_kill;
			kill_region(doc, false);
			return true;
		case R_KEY_Y:
			take_count();
			yank(doc);
			return true;
		case R_KEY_SLASH:
		case R_KEY_MINUS: // C-_ is C-/ on most keyboards
			if (key == R_KEY_MINUS && !shift) return false;
			for (int k = take_count(); k > 0; --k) Rtext_editor_undo(doc.editor());
			return true;
		case R_KEY_S:
		case R_KEY_R:
			take_count();
			app_.commands().run("find.show");
			return true;
		default:
			(void)was_yank;
			prefix_ = 0;
			return false;
		}
	}

	template <class Step>
	bool repeat(Document& doc, Step step, bool forward) {
		const int n = take_count();
		TextPos p = point(doc);
		for (int k = 0; k < n; ++k) {
			const TextPos q = step(p);
			if (q == p) {
				// across the line break
				if (forward && p.line + 1 < doc.line_count()) p = { p.line + 1, 0 };
				else if (!forward && p.line > 0) p = { p.line - 1, static_cast<int>(doc.line(p.line - 1).size()) };
			} else {
				p = q;
			}
		}
		move_to(doc, p);
		return true;
	}

	bool meta_key(Document& doc, RKey key, bool shift) {
		const bool was_yank = last_yank_, was_kill = last_kill_;
		last_kill_ = last_yank_ = false;
		vertical_mode_ = false;
		switch (key) {
		case R_KEY_F: {
			TextPos p = point(doc);
			for (int k = take_count(); k > 0; --k) p = word_forward(doc, p);
			move_to(doc, p);
			return true;
		}
		case R_KEY_B: {
			TextPos p = point(doc);
			for (int k = take_count(); k > 0; --k) p = word_backward(doc, p);
			move_to(doc, p);
			return true;
		}
		case R_KEY_D: {
			// kill the next word
			const TextPos p = point(doc);
			TextPos q = p;
			for (int k = take_count(); k > 0; --k) q = word_forward(doc, q);
			if (q == p) return true;
			doc.select(p, q);
			kill_push(doc.selected_text(), was_kill);
			doc.insert("");
			last_kill_ = true;
			return true;
		}
		case R_KEY_W:
			take_count();
			kill_region(doc, true);
			return true;
		case R_KEY_Y:
			last_yank_ = was_yank;
			yank_pop(doc);
			return true;
		case R_KEY_X:
			take_count();
			app_.commands().run("palette.commands");
			return true;
		case R_KEY_V: return move_vertical(doc, -20 * take_count());
		case R_KEY_COMMA:
			if (!shift) return false;
			take_count();
			move_to(doc, { 0, 0 }); // M-<
			return true;
		case R_KEY_PERIOD: {
			if (!shift) return false;
			take_count();
			const int last = doc.line_count() - 1;
			move_to(doc, { last, static_cast<int>(doc.line(last).size()) }); // M->
			return true;
		}
		default: return false;
		}
	}

	// C-x prefix (emacs.odin: emacs_handle_prefix_x)
	bool prefix_x(RKey key, bool ctrl) {
		auto run = [this](const char* id) {
			app_.commands().run(id);
			return true;
		};
		if (ctrl) {
			switch (key) {
			case R_KEY_S: return run("file.save");
			case R_KEY_C: return run("file.quit");
			case R_KEY_F: return run("palette.files");
			case R_KEY_W: return run("file.save_as");
			default: return true; // unknown C-x chords do nothing
			}
		}
		switch (key) {
		case R_KEY_B: return run("workspace.recent");
		case R_KEY_K: return run("file.close");
		case R_KEY_O: return run("pane.next");
		case R_KEY_2:
		case R_KEY_3: return run("pane.split");
		case R_KEY_1:
		case R_KEY_0: return run("pane.close");
		case R_KEY_H: return run("edit.select_all");
		case R_KEY_U: return run("edit.undo");
		default: return true;
		}
	}

	EditorApp& app_;
	std::deque<std::string> ring_;
	size_t yank_index_ = 0;
	TextPos yank_start_, mark_;
	bool mark_active_ = false;
	bool cx_ = false;
	int prefix_ = 0;
	bool prefix_typing_ = false, prefix_digits_ = false;
	bool last_kill_ = false, last_yank_ = false;
	bool swallow_text_ = false;
	int goal_col_ = 0;
	bool vertical_ = false, vertical_mode_ = false;
};

} // namespace

std::unique_ptr<KeymapLayer> make_emacs_layer(EditorApp& app) { return std::make_unique<EmacsLayer>(app); }

} // namespace ed
