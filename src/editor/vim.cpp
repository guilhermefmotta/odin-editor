// Vim keymap layer (port of vim.odin, vim_motions.odin, vim_textobj.odin).
//
// The Raven TextEditor does the typing in Insert mode; everywhere else this
// layer consumes the keys and edits through the Document API. Normal-mode
// commands are read from the characters of R_EVENT_TEXT (the key-down of a
// printable key is swallowed), so a command is a sequence of code points
// parsed incrementally: ["x][count]op[count](motion | text object), or a
// simple command. Every key is also kept as a VimKey, which is what dot repeat
// and macros replay.
#include "editor/keymap.hpp"

#include "app/editor_app.hpp"
#include "core/files.hpp"
#include "editor/document.hpp"
#include "editor/document_manager.hpp"
#include "features/outline.hpp"

#include <algorithm>
#include <climits>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ed {

namespace {

// ---------------------------------------------------------------------------
//  Text helpers (UTF-8, byte columns)
// ---------------------------------------------------------------------------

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

// the column of the last character, 0 on an empty line
int last_col(std::string_view s) { return s.empty() ? 0 : prev_col(s, static_cast<int>(s.size())); }

int first_nonblank(std::string_view s) {
	int i = 0;
	while (i < static_cast<int>(s.size()) && (s[static_cast<size_t>(i)] == ' ' || s[static_cast<size_t>(i)] == '\t')) ++i;
	return i;
}

std::string utf8(char32_t cp) {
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

// 0 blank, 1 word, 2 punctuation; big words: 0 blank, 1 anything else
int char_class(char c, bool big) {
	const auto u = static_cast<unsigned char>(c);
	if (c == ' ' || c == '\t') return 0;
	if (big) return 1;
	if (u >= 0x80 || std::isalnum(u) || c == '_') return 1;
	return 2;
}

bool is_upper_ascii(char c) { return c >= 'A' && c <= 'Z'; }
bool is_lower_ascii(char c) { return c >= 'a' && c <= 'z'; }

// ---------------------------------------------------------------------------
//  Keys
// ---------------------------------------------------------------------------

struct VimKey {
	bool text = false;
	char32_t cp = 0;
	RKey key = R_KEY_UNKNOWN;
	Ruint mods = 0;
};

VimKey esc_key() { return { false, 0, R_KEY_ESCAPE, 0 }; }

constexpr char32_t kCtrlB = 0x02, kCtrlD = 0x04, kCtrlF = 0x06, kCtrlR = 0x12, kCtrlU = 0x15, kCtrlV = 0x16;

enum class Mode { Normal, Insert, Visual, VisualLine, VisualBlock, Replace, CommandLine };
enum class Result { Incomplete, Done, Changed, ChangedInsert };

struct Register {
	std::string text;
	bool linewise = false;
};

struct Motion {
	char32_t m = 0, arg = 0;
};

struct MotionResult {
	TextPos pos;
	bool ok = true;
	bool linewise = false;
	bool inclusive = false;
	bool vertical = false; // keeps the wanted column
};

// ---------------------------------------------------------------------------
//  The layer
// ---------------------------------------------------------------------------

class VimLayer final : public KeymapLayer {
public:
	explicit VimLayer(EditorApp& app) : app_(app) {}

	void reset() override {
		pending_.clear();
		cmd_keys_.clear();
		dot_pending_ = false;
		macro_recording_ = 0;
		cmdline_.clear();
		set_mode(Mode::Normal, nullptr);
	}

	bool handle(Document& doc, const REvent& event) override {
		VimKey k;
		if (event.type == R_EVENT_TEXT) {
			k.text = true;
			k.cp = event.codepoint;
		} else {
			k.key = event.key;
			k.mods = event.modifiers;
		}
		if (macro_recording_ && !replaying_ && !trivial(k)) macro_buf_.push_back(k);
		return process(doc, k, true);
	}

	std::string label() const override {
		switch (mode_) {
		case Mode::Insert: return "INSERT";
		case Mode::Visual: return "VISUAL";
		case Mode::VisualLine: return "V-LINE";
		case Mode::VisualBlock: return "V-BLOCK";
		case Mode::Replace: return "REPLACE";
		case Mode::CommandLine: return "COMMAND";
		default: return macro_recording_ ? "NORMAL (rec)" : "NORMAL";
		}
	}

private:
	// a printable key-down: its character arrives as R_EVENT_TEXT
	static bool printable_down(const VimKey& k) {
		return !k.text && k.key > 0 && k.key < 256 && !(k.mods & (R_MOD_CTRL | R_MOD_SUPER | R_MOD_ALT));
	}
	static bool trivial(const VimKey& k) { return printable_down(k) || (k.text && k.cp < 0x20); }
	static bool is_visual(Mode m) { return m == Mode::Visual || m == Mode::VisualLine || m == Mode::VisualBlock; }

	void set_mode(Mode mode, Document* doc) {
		if (mode == mode_) return;
		mode_ = mode;
		if (doc) app_.refresh_chrome();
	}

	bool process(Document& doc, const VimKey& k, bool live) {
		switch (mode_) {
		case Mode::Insert:
		case Mode::Replace: return handle_insert(doc, k, live);
		case Mode::CommandLine: return handle_cmdline(doc, k);
		default: return handle_normal(doc, k);
		}
	}

	// -----------------------------------------------------------------------
	//  Insert / Replace
	// -----------------------------------------------------------------------

	bool handle_insert(Document& doc, const VimKey& k, bool live) {
		const bool escape = !k.text && (k.key == R_KEY_ESCAPE || ((k.mods & R_MOD_CTRL) && (k.key == R_KEY_LEFT_BRACKET || k.key == R_KEY_C)));
		if (escape) {
			flush(doc);
			finish_insert(doc);
			return true;
		}
		if (trivial(k) && !(!live && k.text)) {
			// the key-down of a letter: the editor waits for its text
			return false;
		}
		if (!insert_replay_) {
			insert_keys_.push_back(k);
			if (dot_pending_) cmd_keys_.push_back(k);
		}
		if (live) {
			if (mode_ == Mode::Replace) {
				if (k.text && k.cp >= 0x20) {
					overwrite(doc, k.cp);
					return true;
				}
				if (!k.text && k.key == R_KEY_BACKSPACE) {
					const TextPos p = doc.cursor();
					doc.set_cursor({ p.line, prev_col(doc.line(p.line), p.column) });
					return true;
				}
			}
			return false;
		}
		// replayed: do what the editor would have done
		if (k.text) {
			if (k.cp < 0x20) return true;
			if (mode_ == Mode::Replace) {
				flush(doc);
				overwrite(doc, k.cp);
			} else {
				typed_ += utf8(k.cp);
			}
			return true;
		}
		switch (k.key) {
		case R_KEY_ENTER:
		case R_KEY_KP_ENTER: {
			flush(doc);
			const TextPos p = doc.cursor();
			const std::string_view line = doc.line(p.line);
			const std::string indent(line.substr(0, static_cast<size_t>(std::min(first_nonblank(line), p.column))));
			doc.insert("\n" + indent);
			return true;
		}
		case R_KEY_TAB: typed_ += indent_unit(); return true;
		case R_KEY_BACKSPACE: {
			flush(doc);
			const TextPos p = doc.cursor();
			if (p.column > 0) doc.replace({ { p.line, prev_col(doc.line(p.line), p.column) }, p }, "");
			else if (p.line > 0) doc.replace({ { p.line - 1, static_cast<int>(doc.line(p.line - 1).size()) }, p }, "");
			return true;
		}
		case R_KEY_DELETE: {
			flush(doc);
			const TextPos p = doc.cursor();
			const std::string_view line = doc.line(p.line);
			if (p.column < static_cast<int>(line.size())) doc.replace({ p, { p.line, next_col(line, p.column) } }, "");
			return true;
		}
		case R_KEY_LEFT:
		case R_KEY_RIGHT:
		case R_KEY_UP:
		case R_KEY_DOWN: {
			flush(doc);
			TextPos p = doc.cursor();
			const std::string_view line = doc.line(p.line);
			if (k.key == R_KEY_LEFT) p.column = prev_col(line, p.column);
			else if (k.key == R_KEY_RIGHT) p.column = next_col(line, p.column);
			else {
				p.line = std::clamp(p.line + (k.key == R_KEY_UP ? -1 : 1), 0, doc.line_count() - 1);
				p.column = std::min(p.column, static_cast<int>(doc.line(p.line).size()));
			}
			doc.set_cursor(p);
			return true;
		}
		default: return true;
		}
	}

	void flush(Document& doc) {
		if (typed_.empty()) return;
		doc.insert(typed_);
		typed_.clear();
	}

	void overwrite(Document& doc, char32_t cp) {
		const TextPos p = doc.cursor();
		const std::string_view line = doc.line(p.line);
		if (p.column < static_cast<int>(line.size())) doc.replace({ p, { p.line, next_col(line, p.column) } }, utf8(cp));
		else doc.insert(utf8(cp));
	}

	void replay_insert_keys(Document& doc) {
		insert_replay_ = true;
		for (const VimKey& key : insert_keys_) handle_insert(doc, key, false);
		flush(doc);
		insert_replay_ = false;
	}

	void enter_insert(Document& doc, int repeat, Mode mode = Mode::Insert) {
		insert_keys_.clear();
		insert_repeat_ = std::max(1, repeat);
		set_mode(mode, &doc);
	}

	void finish_insert(Document& doc) {
		if (insert_repeat_ > 1) {
			for (int i = 1; i < insert_repeat_; ++i) replay_insert_keys(doc);
		}
		insert_repeat_ = 1;
		if (block_insert_) {
			block_insert_ = false;
			// the text typed on the first line goes on the others, at the same column
			for (int line = block_top_ + 1; line <= block_bottom_ && line < doc.line_count(); ++line) {
				const std::string_view s = doc.line(line);
				if (block_append_ ? false : static_cast<int>(s.size()) < block_col_) continue;
				doc.set_cursor({ line, std::min(block_col_, static_cast<int>(s.size())) });
				replay_insert_keys(doc);
			}
			doc.set_cursor({ block_top_, block_col_ });
		}
		const TextPos p = doc.cursor();
		if (p.column > 0) doc.set_cursor({ p.line, prev_col(doc.line(p.line), p.column) });
		if (dot_pending_) {
			cmd_keys_.push_back(esc_key());
			last_change_ = cmd_keys_;
			dot_pending_ = false;
		}
		set_mode(Mode::Normal, &doc);
	}

	std::string indent_unit() const {
		const Config& c = app_.config();
		return c.use_spaces ? std::string(static_cast<size_t>(c.tab_size), ' ') : std::string("\t");
	}

	// -----------------------------------------------------------------------
	//  Command line (":", "/", "?")
	// -----------------------------------------------------------------------

	void open_cmdline(Document& doc, char32_t kind) {
		cmdline_kind_ = kind;
		cmdline_.clear();
		set_mode(Mode::CommandLine, &doc);
		show_cmdline();
	}

	void show_cmdline() { app_.status(utf8(cmdline_kind_) + cmdline_); }

	bool handle_cmdline(Document& doc, const VimKey& k) {
		if (k.text) {
			if (k.cp >= 0x20) {
				cmdline_ += utf8(k.cp);
				show_cmdline();
			}
			return true;
		}
		if (printable_down(k)) return true;
		switch (k.key) {
		case R_KEY_ESCAPE:
			set_mode(Mode::Normal, &doc);
			app_.status("");
			return true;
		case R_KEY_BACKSPACE:
			if (cmdline_.empty()) {
				set_mode(Mode::Normal, &doc);
				app_.status("");
			} else {
				cmdline_.erase(static_cast<size_t>(prev_col(cmdline_, static_cast<int>(cmdline_.size()))));
				show_cmdline();
			}
			return true;
		case R_KEY_ENTER:
		case R_KEY_KP_ENTER: {
			const std::string line = cmdline_;
			const char32_t kind = cmdline_kind_;
			set_mode(Mode::Normal, &doc);
			if (kind == U':') execute_ex(doc, line);
			else {
				if (!line.empty()) last_search_ = line;
				search_forward_ = kind == U'/';
				search_jump(doc, search_forward_, 1);
			}
			return true;
		}
		default: return true;
		}
	}

	void execute_ex(Document& doc, std::string c) {
		while (!c.empty() && c.front() == ' ') c.erase(0, 1);
		while (!c.empty() && c.back() == ' ') c.pop_back();
		app_.status("");
		if (c.empty()) return;
		if (std::all_of(c.begin(), c.end(), [](char ch) { return ch >= '0' && ch <= '9'; })) {
			const int line = std::clamp(std::atoi(c.c_str()) - 1, 0, doc.line_count() - 1);
			doc.set_cursor({ line, first_nonblank(doc.line(line)) });
			doc.scroll_to_line(line);
			return;
		}
		auto run = [this](const char* id) { app_.commands().run(id); };
		if (c == "w") run("file.save");
		else if (c == "wa") run("file.save_all");
		else if (c == "q") {
			if (doc.modified()) app_.status("E37: No write since last change (add ! to override)");
			else run("file.close");
		} else if (c == "q!") {
			doc.set_modified(false);
			run("file.close");
		} else if (c == "wq" || c == "x" || c == "wq!" || c == "x!") {
			run("file.save");
			if (!doc.modified()) run("file.close");
		} else if (c == "qa" || c == "qa!" || c == "quitall" || c == "quitall!") run("file.quit");
		else if (c == "tabn" || c == "tabnext") run("tab.next");
		else if (c == "tabp" || c == "tabprev" || c == "tabprevious" || c == "tabN") run("tab.prev");
		else if (c == "tabclose") run("file.close");
		else if (c == "sp" || c == "split" || c == "vs" || c == "vsp" || c == "vsplit") run("pane.split");
		else if (c == "clo" || c == "close") run("pane.close");
		else if (c.rfind("e ", 0) == 0 || c.rfind("tabe ", 0) == 0 || c.rfind("tabnew ", 0) == 0) {
			std::string path = c.substr(c.find(' ') + 1);
			fs::path target = path;
			if (target.is_relative() && !doc.untitled()) target = doc.path().parent_path() / target;
			app_.docs().open(target);
		} else if (c.rfind("s/", 0) == 0 || c.rfind("%s/", 0) == 0) substitute(doc, c);
		else app_.status("E492: Not an editor command: {}", c);
	}

	// :s/old/new/[g] on the line, :%s/old/new/[g] on every line (plain text)
	void substitute(Document& doc, const std::string& c) {
		const bool all_lines = c[0] == '%';
		std::string body = c.substr(all_lines ? 3 : 2);
		const size_t mid = body.find('/');
		if (mid == std::string::npos) return;
		const std::string from = body.substr(0, mid);
		std::string rest = body.substr(mid + 1);
		const size_t end = rest.find('/');
		const bool global = end != std::string::npos && rest.find('g', end) != std::string::npos;
		const std::string to = end == std::string::npos ? rest : rest.substr(0, end);
		if (from.empty()) return;
		const int first = all_lines ? 0 : doc.cursor().line;
		const int last = all_lines ? doc.line_count() - 1 : first;
		std::string out;
		int changes = 0;
		for (int l = first; l <= last; ++l) {
			std::string line(doc.line(l));
			size_t at = 0;
			while ((at = line.find(from, at)) != std::string::npos) {
				line.replace(at, from.size(), to);
				at += to.size();
				++changes;
				if (!global) break;
			}
			out += line;
			if (l < last) out += '\n';
		}
		if (changes) doc.replace({ { first, 0 }, { last, static_cast<int>(doc.line(last).size()) } }, out);
		app_.status("{} substitution{}", changes, changes == 1 ? "" : "s");
	}

	// -----------------------------------------------------------------------
	//  Normal and visual: keys to code points
	// -----------------------------------------------------------------------

	bool handle_normal(Document& doc, const VimKey& k) {
		char32_t cp = 0;
		if (k.text) {
			if (k.cp < 0x20) return true;
			cp = k.cp;
		} else {
			const bool ctrl = (k.mods & R_MOD_CTRL) != 0;
			if (ctrl && !(k.mods & (R_MOD_SUPER | R_MOD_ALT))) {
				switch (k.key) {
				case R_KEY_R: cp = kCtrlR; break;
				case R_KEY_V: cp = kCtrlV; break;
				case R_KEY_D: cp = kCtrlD; break;
				case R_KEY_U: cp = kCtrlU; break;
				case R_KEY_F: cp = kCtrlF; break;
				case R_KEY_B: cp = kCtrlB; break;
				case R_KEY_LEFT_BRACKET:
				case R_KEY_C: return escape(doc);
				default: return false; // a shortcut of the window
				}
			} else if (k.mods & (R_MOD_SUPER | R_MOD_ALT | R_MOD_CTRL)) {
				return false;
			} else {
				switch (k.key) {
				case R_KEY_ESCAPE: return escape(doc);
				case R_KEY_ENTER:
				case R_KEY_KP_ENTER: cp = U'+'; break;
				case R_KEY_BACKSPACE:
				case R_KEY_LEFT: cp = U'h'; break;
				case R_KEY_RIGHT: cp = U'l'; break;
				case R_KEY_UP: cp = U'k'; break;
				case R_KEY_DOWN: cp = U'j'; break;
				case R_KEY_DELETE: cp = U'x'; break;
				case R_KEY_HOME: cp = U'0'; break;
				case R_KEY_END: cp = U'$'; break;
				case R_KEY_PAGE_DOWN: cp = kCtrlF; break;
				case R_KEY_PAGE_UP: cp = kCtrlB; break;
				case R_KEY_TAB: return true;
				default:
					if (printable_down(k)) return true;
					return false;
				}
			}
		}
		if (pending_.empty() && !replaying_dot_) cmd_keys_.clear();
		if (!replaying_dot_) cmd_keys_.push_back(k);
		pending_.push_back(cp);
		const Result r = is_visual(mode_) ? run_visual(doc) : run_normal(doc);
		if (r == Result::Incomplete) return true;
		pending_.clear();
		if (r == Result::Changed && !replaying_dot_) last_change_ = cmd_keys_;
		if (r == Result::ChangedInsert && !replaying_dot_) dot_pending_ = true;
		if (mode_ == Mode::Normal) clamp_normal(doc);
		return true;
	}

	bool escape(Document& doc) {
		pending_.clear();
		if (is_visual(mode_)) leave_visual(doc, std::min(anchor_, vcursor_));
		return true;
	}

	void clamp_normal(Document& doc) {
		const TextPos p = doc.cursor();
		const std::string_view line = doc.line(p.line);
		if (!line.empty() && p.column >= static_cast<int>(line.size())) doc.set_cursor({ p.line, last_col(line) });
	}

	// -----------------------------------------------------------------------
	//  Parsing
	// -----------------------------------------------------------------------

	static bool digit(char32_t c) { return c >= U'0' && c <= U'9'; }

	int read_count(size_t& i) const {
		int n = 0;
		if (i < pending_.size() && digit(pending_[i]) && pending_[i] != U'0') {
			while (i < pending_.size() && digit(pending_[i])) n = std::min(n * 10 + static_cast<int>(pending_[i++] - U'0'), 99999);
		}
		return n;
	}

	// a motion at pending_[i]: Incomplete when it needs more keys, Done when read, Changed = invalid
	Result parse_motion(size_t& i, Motion& m) const {
		if (i >= pending_.size()) return Result::Incomplete;
		const char32_t c = pending_[i];
		static constexpr std::u32string_view simple = U"hjklwWbBeE0^$G%{}+-_;,nN*#lHML";
		if (c == U'f' || c == U'F' || c == U't' || c == U'T') {
			if (i + 1 >= pending_.size()) return Result::Incomplete;
			m = { c, pending_[i + 1] };
			i += 2;
			return Result::Done;
		}
		if (c == U'g') {
			if (i + 1 >= pending_.size()) return Result::Incomplete;
			if (pending_[i + 1] == U'g' || pending_[i + 1] == U'e' || pending_[i + 1] == U'_') {
				// gg, ge (0x1E), g_
				m = { pending_[i + 1] == U'g' ? U'g' : pending_[i + 1] == U'e' ? char32_t(0x1E) : U'_' };
				i += 2;
				return Result::Done;
			}
			return Result::Changed;
		}
		if (simple.find(c) != std::u32string_view::npos || c == kCtrlD || c == kCtrlU || c == kCtrlF || c == kCtrlB) {
			m = { c };
			++i;
			return Result::Done;
		}
		return Result::Changed;
	}

	// -----------------------------------------------------------------------
	//  Normal mode
	// -----------------------------------------------------------------------

	Result run_normal(Document& doc) {
		size_t i = 0;
		char32_t reg = 0;
		if (pending_[0] == U'"') {
			if (pending_.size() < 2) return Result::Incomplete;
			reg = pending_[1];
			i = 2;
		}
		const int count1 = read_count(i);
		if (i >= pending_.size()) return Result::Incomplete;
		const char32_t c = pending_[i];
		const int n = std::max(1, count1);
		const TextPos cur = doc.cursor();

		// operators: d c y > < and g~ gu gU
		char32_t op = 0;
		size_t op_end = i + 1;
		if (c == U'd' || c == U'c' || c == U'y' || c == U'>' || c == U'<') op = c;
		else if (c == U'g' && i + 1 < pending_.size() && (pending_[i + 1] == U'~' || pending_[i + 1] == U'u' || pending_[i + 1] == U'U')) {
			op = pending_[i + 1] == U'~' ? U'~' : pending_[i + 1] == U'u' ? 0x75 + 0x100 : 0x55 + 0x100;
			op_end = i + 2;
		}
		if (op) return run_operator(doc, reg, count1, op, op_end, c);

		switch (c) {
		case U'i': enter_insert(doc, n); return Result::ChangedInsert;
		case U'a': {
			const std::string_view line = doc.line(cur.line);
			if (!line.empty()) doc.set_cursor({ cur.line, next_col(line, cur.column) });
			enter_insert(doc, n);
			return Result::ChangedInsert;
		}
		case U'I': doc.set_cursor({ cur.line, first_nonblank(doc.line(cur.line)) }); enter_insert(doc, n); return Result::ChangedInsert;
		case U'A': doc.set_cursor({ cur.line, static_cast<int>(doc.line(cur.line).size()) }); enter_insert(doc, n); return Result::ChangedInsert;
		case U'o':
		case U'O': open_line(doc, c == U'o'); enter_insert(doc, n); return Result::ChangedInsert;
		case U'R': enter_insert(doc, 1, Mode::Replace); return Result::ChangedInsert;
		case U'v': enter_visual(doc, Mode::Visual); return Result::Done;
		case U'V': enter_visual(doc, Mode::VisualLine); return Result::Done;
		case kCtrlV: enter_visual(doc, Mode::VisualBlock); return Result::Done;
		case U'x': return delete_chars(doc, reg, n, true);
		case U'X': return delete_chars(doc, reg, n, false);
		case U's': {
			delete_chars(doc, reg, n, true);
			enter_insert(doc, 1);
			return Result::ChangedInsert;
		}
		case U'S': return linewise_op(doc, reg, U'c', cur.line, cur.line + n - 1);
		case U'D': return operate(doc, reg, U'd', cur, end_of_line(doc, cur, n), false, true);
		case U'C': {
			operate(doc, reg, U'd', cur, end_of_line(doc, cur, n), false, true);
			enter_insert(doc, 1);
			return Result::ChangedInsert;
		}
		case U'Y': return linewise_op(doc, reg, U'y', cur.line, cur.line + n - 1);
		case U'p':
		case U'P': paste(doc, reg, n, c == U'p'); return Result::Changed;
		case U'~': return toggle_case(doc, n);
		case U'J': return join(doc, cur.line, std::max(2, n), true);
		case U'u':
			for (int k = 0; k < n; ++k) Rtext_editor_undo(doc.editor());
			return Result::Done;
		case kCtrlR:
			for (int k = 0; k < n; ++k) Rtext_editor_redo(doc.editor());
			return Result::Done;
		case U'.': repeat_change(doc, n); return Result::Done;
		case U':': open_cmdline(doc, U':'); return Result::Done;
		case U'/':
		case U'?': open_cmdline(doc, c); return Result::Done;
		case U'r': {
			if (i + 1 >= pending_.size()) return Result::Incomplete;
			return replace_chars(doc, pending_[i + 1], n);
		}
		case U'q': {
			if (macro_recording_) {
				// the "q" that stops the recording is not part of the macro
				if (!macro_buf_.empty()) macro_buf_.pop_back();
				macros_[macro_recording_] = macro_buf_;
				app_.status("recorded @{}", utf8(macro_recording_));
				macro_recording_ = 0;
				app_.refresh_chrome();
				return Result::Done;
			}
			if (i + 1 >= pending_.size()) return Result::Incomplete;
			macro_recording_ = pending_[i + 1];
			macro_buf_.clear();
			app_.status("recording @{}", utf8(macro_recording_));
			app_.refresh_chrome();
			return Result::Done;
		}
		case U'@': {
			if (i + 1 >= pending_.size()) return Result::Incomplete;
			char32_t r = pending_[i + 1];
			if (r == U'@') r = last_macro_;
			play_macro(doc, r, n);
			return Result::Done;
		}
		case U'z': {
			if (i + 1 >= pending_.size()) return Result::Incomplete;
			doc.scroll_to_line(cur.line);
			return Result::Done;
		}
		case U'g': {
			if (i + 1 >= pending_.size()) return Result::Incomplete;
			const char32_t g = pending_[i + 1];
			if (g == U'J') return join(doc, cur.line, std::max(2, n), false);
			if (g == U't') { app_.commands().run("tab.next"); return Result::Done; }
			if (g == U'T') { app_.commands().run("tab.prev"); return Result::Done; }
			if (g == U'd') { app_.outline().goto_definition(); return Result::Done; }
			break; // gg, ge, g_ are motions
		}
		default: break;
		}

		// a motion moves the cursor
		size_t j = i;
		Motion m;
		const Result r = parse_motion(j, m);
		if (r != Result::Done) return r == Result::Incomplete ? Result::Incomplete : Result::Done;
		const MotionResult mr = eval_motion(doc, cur, m, count1, 0);
		if (!mr.ok) return Result::Done;
		TextPos to = mr.pos;
		if (!mr.linewise) {
			const std::string_view line = doc.line(to.line);
			if (!line.empty() && to.column >= static_cast<int>(line.size())) to.column = last_col(line);
		}
		doc.set_cursor(to);
		doc.scroll_to_line(to.line);
		if (!mr.vertical) want_col_ = m.m == U'$' ? INT_MAX : to.column;
		return Result::Done;
	}

	Result run_operator(Document& doc, char32_t reg, int count1, char32_t op, size_t i, char32_t op_key) {
		const TextPos cur = doc.cursor();
		const int count2 = read_count(i);
		if (i >= pending_.size()) return Result::Incomplete;
		const int total = std::max(1, count1) * std::max(1, count2);
		const bool have_count = count1 || count2;
		const char32_t c = pending_[i];
		// dd cc yy >> << g~~ guu gUU
		const bool doubled = (op_key != U'g' && c == op_key) || (op_key == U'g' && (c == U'~' || c == U'u' || c == U'U'));
		if (doubled) return linewise_op(doc, reg, op, cur.line, std::min(cur.line + total - 1, doc.line_count() - 1));
		// text objects
		if (c == U'i' || c == U'a') {
			if (i + 1 >= pending_.size()) return Result::Incomplete;
			TextRange range;
			if (!text_object(doc, cur, c == U'a', pending_[i + 1], total, range)) return Result::Done;
			return operate(doc, reg, op, range.from, range.to, false, false);
		}
		Motion m;
		const Result r = parse_motion(i, m);
		if (r != Result::Done) return r == Result::Incomplete ? Result::Incomplete : Result::Done;
		// cw on a word changes to its end (Vim's special case)
		if (op == U'c' && (m.m == U'w' || m.m == U'W')) {
			const bool big = m.m == U'W';
			if (cls_at(doc, cur, big) > 0) {
				TextPos p = cur;
				for (int k = 0; k < total; ++k) {
					// on the last character of a word, the first "e" would reach the next word
					if (k == 0 && at_word_end(doc, p, big)) continue;
					p = word_end(doc, p, big);
				}
				return operate(doc, reg, op, cur, p, true, false);
			}
		}
		const MotionResult mr = eval_motion(doc, cur, m, have_count ? total : 0, op);
		if (!mr.ok) return Result::Done;
		if (mr.linewise) return linewise_op(doc, reg, op, std::min(cur.line, mr.pos.line), std::max(cur.line, mr.pos.line));
		return operate(doc, reg, op, cur, mr.pos, mr.inclusive, false);
	}

	// -----------------------------------------------------------------------
	//  Motions
	// -----------------------------------------------------------------------

	int cls_at(Document& doc, TextPos p, bool big) const {
		const std::string_view line = doc.line(p.line);
		if (p.column >= static_cast<int>(line.size())) return -1; // end of line
		return char_class(line[static_cast<size_t>(p.column)], big);
	}

	bool advance(Document& doc, TextPos& p) const {
		const std::string_view line = doc.line(p.line);
		if (p.column < static_cast<int>(line.size())) {
			p.column = next_col(line, p.column);
			return true;
		}
		if (p.line + 1 >= doc.line_count()) return false;
		++p.line;
		p.column = 0;
		return true;
	}

	bool retreat(Document& doc, TextPos& p) const {
		if (p.column > 0) {
			p.column = prev_col(doc.line(p.line), p.column);
			return true;
		}
		if (p.line == 0) return false;
		--p.line;
		p.column = static_cast<int>(doc.line(p.line).size());
		return true;
	}

	bool empty_line_at(Document& doc, TextPos p) const { return p.column == 0 && doc.line(p.line).empty(); }

	bool at_word_end(Document& doc, TextPos p, bool big) const {
		const int c = cls_at(doc, p, big);
		TextPos q = p;
		return !advance(doc, q) || q.line != p.line || cls_at(doc, q, big) != c;
	}

	TextPos word_forward(Document& doc, TextPos p, bool big) const {
		const int c = cls_at(doc, p, big);
		if (c > 0) {
			while (cls_at(doc, p, big) == c) {
				if (!advance(doc, p)) return p;
			}
		}
		for (;;) {
			const int k = cls_at(doc, p, big);
			if (k > 0) return p;
			const int line = p.line;
			if (!advance(doc, p)) return p;
			if (p.line != line && empty_line_at(doc, p)) return p;
		}
	}

	TextPos word_end(Document& doc, TextPos p, bool big) const {
		if (!advance(doc, p)) return p;
		while (cls_at(doc, p, big) <= 0) {
			if (!advance(doc, p)) return p;
		}
		const int c = cls_at(doc, p, big);
		for (;;) {
			TextPos q = p;
			if (!advance(doc, q) || cls_at(doc, q, big) != c) return p;
			p = q;
		}
	}

	TextPos word_back(Document& doc, TextPos p, bool big) const {
		if (!retreat(doc, p)) return p;
		while (cls_at(doc, p, big) <= 0) {
			if (empty_line_at(doc, p)) return p;
			if (!retreat(doc, p)) return p;
		}
		const int c = cls_at(doc, p, big);
		for (;;) {
			TextPos q = p;
			if (!retreat(doc, q) || q.line != p.line || cls_at(doc, q, big) != c) return p;
			p = q;
		}
	}

	TextPos word_end_back(Document& doc, TextPos p, bool big) const {
		// ge: the end of the previous word
		const int c = cls_at(doc, p, big);
		while (c > 0 && cls_at(doc, p, big) == c) {
			if (!retreat(doc, p)) return p;
		}
		while (cls_at(doc, p, big) <= 0) {
			if (empty_line_at(doc, p)) return p;
			if (!retreat(doc, p)) return p;
		}
		return p;
	}

	bool find_char(Document& doc, TextPos& p, char32_t kind, char32_t ch, int count) const {
		const std::string_view line = doc.line(p.line);
		const std::string needle = utf8(ch);
		const bool forward = kind == U'f' || kind == U't';
		int col = p.column;
		for (int k = 0; k < count; ++k) {
			if (forward) {
				int start = next_col(line, col);
				// ";" after "t" must not find the character the cursor stands before
				if (kind == U't' && k == 0 && repeating_find_) start = next_col(line, start);
				const size_t at = static_cast<size_t>(start) >= line.size() ? std::string_view::npos : line.find(needle, static_cast<size_t>(start));
				if (at == std::string_view::npos) return false;
				col = static_cast<int>(at);
			} else {
				int end = col;
				if (kind == U'T' && k == 0 && repeating_find_) end = prev_col(line, end);
				if (end <= 0) return false;
				const size_t at = line.rfind(needle, static_cast<size_t>(end - 1));
				if (at == std::string_view::npos) return false;
				col = static_cast<int>(at);
			}
		}
		if (kind == U't') col = prev_col(line, col);
		else if (kind == U'T') col = next_col(line, col);
		p.column = col;
		return true;
	}

	bool match_bracket(Document& doc, TextPos& p) const {
		static constexpr std::string_view open = "([{", close = ")]}";
		const std::string_view line = doc.line(p.line);
		size_t at = static_cast<size_t>(p.column);
		while (at < line.size() && open.find(line[at]) == std::string_view::npos && close.find(line[at]) == std::string_view::npos) ++at;
		if (at >= line.size()) return false;
		const char c = line[at];
		const bool forward = open.find(c) != std::string_view::npos;
		const char target = forward ? close[open.find(c)] : open[close.find(c)];
		int depth = 0;
		TextPos q{ p.line, static_cast<int>(at) };
		for (int steps = 0; steps < 2000000; ++steps) {
			const std::string_view s = doc.line(q.line);
			if (q.column < static_cast<int>(s.size())) {
				const char ch = s[static_cast<size_t>(q.column)];
				if (ch == c) ++depth;
				else if (ch == target && --depth == 0) {
					p = q;
					return true;
				}
			}
			if (forward ? !advance(doc, q) : !retreat(doc, q)) return false;
		}
		return false;
	}

	bool search_in(Document& doc, TextPos from, bool forward, const std::string& needle, TextPos& found) const {
		if (needle.empty()) return false;
		const int lines = doc.line_count();
		for (int k = 0; k <= lines; ++k) {
			const int l = forward ? (from.line + k) % lines : ((from.line - k) % lines + lines) % lines;
			const std::string_view s = doc.line(l);
			size_t at;
			if (forward) {
				const size_t start = k == 0 ? static_cast<size_t>(next_col(s, from.column)) : 0;
				at = start > s.size() ? std::string_view::npos : s.find(needle, start);
			} else {
				if (k == 0 && from.column == 0) continue;
				const size_t end = k == 0 ? static_cast<size_t>(from.column - 1) : std::string_view::npos;
				at = s.rfind(needle, end);
			}
			if (at != std::string_view::npos) {
				found = { l, static_cast<int>(at) };
				return true;
			}
		}
		return false;
	}

	void search_jump(Document& doc, bool forward, int count) {
		TextPos p = is_visual(mode_) ? vcursor_ : doc.cursor();
		for (int k = 0; k < count; ++k) {
			if (!search_in(doc, p, forward, last_search_, p)) {
				app_.status("Pattern not found: {}", last_search_);
				return;
			}
		}
		move_cursor(doc, p);
	}

	std::string word_under(Document& doc, TextPos p) const {
		const std::string_view s = doc.line(p.line);
		int a = p.column, b = p.column;
		if (a >= static_cast<int>(s.size()) || char_class(s[static_cast<size_t>(a)], false) != 1) return {};
		while (a > 0 && char_class(s[static_cast<size_t>(prev_col(s, a))], false) == 1) a = prev_col(s, a);
		while (b < static_cast<int>(s.size()) && char_class(s[static_cast<size_t>(b)], false) == 1) b = next_col(s, b);
		return std::string(s.substr(static_cast<size_t>(a), static_cast<size_t>(b - a)));
	}

	TextPos end_of_line(Document& doc, TextPos cur, int count) const {
		const int line = std::min(cur.line + count - 1, doc.line_count() - 1);
		return { line, static_cast<int>(doc.line(line).size()) };
	}

	TextPos paragraph(Document& doc, TextPos p, bool forward, int count) const {
		int l = p.line;
		const int last = doc.line_count() - 1;
		for (int k = 0; k < count; ++k) {
			// leave the blank lines we are on, then stop at the next one
			while (l > 0 && l < last && doc.line(l).empty()) l += forward ? 1 : -1;
			while (l > 0 && l < last && !doc.line(l).empty()) l += forward ? 1 : -1;
			if (forward && l >= last) return { last, static_cast<int>(doc.line(last).size()) };
		}
		return { std::clamp(l, 0, last), 0 };
	}

	MotionResult eval_motion(Document& doc, TextPos cur, Motion m, int count, char32_t op) {
		MotionResult r;
		r.pos = cur;
		const int n = std::max(1, count);
		const int last_line = doc.line_count() - 1;
		auto line_at = [&](int l) { return doc.line(std::clamp(l, 0, last_line)); };
		switch (m.m) {
		case U'h':
			for (int k = 0; k < n && r.pos.column > 0; ++k) r.pos.column = prev_col(line_at(r.pos.line), r.pos.column);
			break;
		case U'l': {
			const std::string_view s = line_at(r.pos.line);
			const int limit = op ? static_cast<int>(s.size()) : last_col(s);
			for (int k = 0; k < n && r.pos.column < limit; ++k) r.pos.column = next_col(s, r.pos.column);
			break;
		}
		case U'j':
		case U'k':
		case kCtrlD:
		case kCtrlU:
		case kCtrlF:
		case kCtrlB: {
			int step = m.m == U'j' ? n : m.m == U'k' ? -n : m.m == kCtrlD ? 15 : m.m == kCtrlU ? -15 : m.m == kCtrlF ? 30 : -30;
			const int target = std::clamp(r.pos.line + step, 0, last_line);
			if (target == r.pos.line && (m.m == U'j' || m.m == U'k')) {
				r.ok = op == 0 ? true : false;
				if (op == 0) return r;
			}
			r.pos.line = target;
			const std::string_view s = line_at(target);
			r.pos.column = std::min(want_col_ == INT_MAX ? last_col(s) : want_col_, last_col(s));
			if (s.empty()) r.pos.column = 0;
			else r.pos.column = prev_col(s, next_col(s, r.pos.column)); // on a character boundary
			r.linewise = true;
			r.vertical = true;
			break;
		}
		case U'+':
		case U'-':
		case U'_': {
			const int target = std::clamp(r.pos.line + (m.m == U'+' ? n : m.m == U'-' ? -n : n - 1), 0, last_line);
			r.pos = { target, first_nonblank(line_at(target)) };
			r.linewise = true;
			break;
		}
		case U'w':
		case U'W': {
			const bool big = m.m == U'W';
			for (int k = 0; k < n; ++k) {
				const TextPos before = r.pos;
				r.pos = word_forward(doc, r.pos, big);
				// "dw" on the last word of a line stops at the end of that line
				if (op && k == n - 1 && r.pos.line > before.line && !line_at(before.line).empty()) {
					r.pos = { before.line, static_cast<int>(line_at(before.line).size()) };
				}
			}
			break;
		}
		case U'e':
		case U'E':
			for (int k = 0; k < n; ++k) r.pos = word_end(doc, r.pos, m.m == U'E');
			r.inclusive = true;
			break;
		case 0x1E: // ge
			for (int k = 0; k < n; ++k) r.pos = word_end_back(doc, r.pos, false);
			r.inclusive = true;
			break;
		case U'b':
		case U'B':
			for (int k = 0; k < n; ++k) r.pos = word_back(doc, r.pos, m.m == U'B');
			break;
		case U'0': r.pos.column = 0; break;
		case U'^': r.pos.column = first_nonblank(line_at(r.pos.line)); break;
		case U'$':
			r.pos = end_of_line(doc, r.pos, n);
			if (!op) r.pos.column = last_col(line_at(r.pos.line));
			r.inclusive = false; // the end is already past the last character
			break;
		case U'G':
		case U'g': {
			const int target = count ? std::clamp(count - 1, 0, last_line) : (m.m == U'G' ? last_line : 0);
			r.pos = { target, first_nonblank(line_at(target)) };
			r.linewise = true;
			break;
		}
		case U'f':
		case U'F':
		case U't':
		case U'T':
			last_find_ = m;
			if (!find_char(doc, r.pos, m.m, m.arg, n)) r.ok = false;
			r.inclusive = m.m == U'f' || m.m == U't';
			break;
		case U';':
		case U',': {
			if (!last_find_.m) {
				r.ok = false;
				break;
			}
			char32_t kind = last_find_.m;
			if (m.m == U',') kind = kind == U'f' ? U'F' : kind == U'F' ? U'f' : kind == U't' ? U'T' : U't';
			repeating_find_ = true;
			r.ok = find_char(doc, r.pos, kind, last_find_.arg, n);
			repeating_find_ = false;
			r.inclusive = kind == U'f' || kind == U't';
			break;
		}
		case U'%':
			r.ok = match_bracket(doc, r.pos);
			r.inclusive = true;
			break;
		case U'{':
		case U'}': r.pos = paragraph(doc, r.pos, m.m == U'}', n); break;
		case U'n':
		case U'N':
		case U'*':
		case U'#': {
			bool forward = search_forward_;
			if (m.m == U'N') forward = !forward;
			if (m.m == U'*' || m.m == U'#') {
				const std::string w = word_under(doc, r.pos);
				if (w.empty()) {
					r.ok = false;
					break;
				}
				last_search_ = w;
				search_forward_ = forward = m.m == U'*';
			}
			for (int k = 0; k < n && r.ok; ++k) r.ok = search_in(doc, r.pos, forward, last_search_, r.pos);
			if (!r.ok) app_.status("Pattern not found: {}", last_search_);
			break;
		}
		default: r.ok = false;
		}
		return r;
	}

	// -----------------------------------------------------------------------
	//  Text objects
	// -----------------------------------------------------------------------

	bool text_object(Document& doc, TextPos cur, bool around, char32_t obj, int count, TextRange& out) const {
		const std::string_view s = doc.line(cur.line);
		if (obj == U'w' || obj == U'W') {
			if (s.empty()) return false;
			const bool big = obj == U'W';
			int a = std::min(cur.column, last_col(s)), b = a;
			const int c = char_class(s[static_cast<size_t>(a)], big);
			auto same = [&](int col) { return col >= 0 && col < static_cast<int>(s.size()) && char_class(s[static_cast<size_t>(col)], big) == c; };
			while (a > 0 && same(prev_col(s, a))) a = prev_col(s, a);
			for (int k = 0; k < count; ++k) {
				while (same(b)) b = next_col(s, b);
				if (k + 1 < count) {
					// the next word (and the blanks between)
					while (b < static_cast<int>(s.size()) && char_class(s[static_cast<size_t>(b)], big) == 0) b = next_col(s, b);
				}
			}
			if (around) {
				const int before = b;
				while (b < static_cast<int>(s.size()) && (s[static_cast<size_t>(b)] == ' ' || s[static_cast<size_t>(b)] == '\t')) ++b;
				if (b == before) {
					while (a > 0 && (s[static_cast<size_t>(a - 1)] == ' ' || s[static_cast<size_t>(a - 1)] == '\t')) --a;
				}
			}
			out = { { cur.line, a }, { cur.line, b } };
			return true;
		}
		if (obj == U'"' || obj == U'\'' || obj == U'`') {
			const char q = static_cast<char>(obj);
			// the pair around the cursor, else the first pair after it
			std::vector<int> quotes;
			for (int i = 0; i < static_cast<int>(s.size()); ++i) {
				if (s[static_cast<size_t>(i)] == q && (i == 0 || s[static_cast<size_t>(i - 1)] != '\\')) quotes.push_back(i);
			}
			for (size_t k = 0; k + 1 < quotes.size(); k += 2) {
				if (cur.column <= quotes[k + 1]) {
					int a = quotes[k], b = quotes[k + 1];
					if (around) {
						++b;
						while (b < static_cast<int>(s.size()) && s[static_cast<size_t>(b)] == ' ') ++b;
					} else {
						++a;
					}
					out = { { cur.line, a }, { cur.line, b } };
					return true;
				}
			}
			return false;
		}
		char open = 0, close = 0;
		switch (obj) {
		case U'(': case U')': case U'b': open = '('; close = ')'; break;
		case U'[': case U']': open = '['; close = ']'; break;
		case U'{': case U'}': case U'B': open = '{'; close = '}'; break;
		case U'<': case U'>': open = '<'; close = '>'; break;
		default: return false;
		}
		// the enclosing opener: backwards, skipping balanced pairs
		TextPos a = cur;
		int depth = 0;
		bool found = false;
		{
			const std::string_view line = doc.line(a.line);
			if (a.column < static_cast<int>(line.size()) && line[static_cast<size_t>(a.column)] == open) found = true;
		}
		for (int steps = 0; !found && steps < 2000000; ++steps) {
			if (!retreat(doc, a)) return false;
			const std::string_view line = doc.line(a.line);
			if (a.column >= static_cast<int>(line.size())) continue;
			const char ch = line[static_cast<size_t>(a.column)];
			if (ch == close) ++depth;
			else if (ch == open) {
				if (depth == 0) found = true;
				else --depth;
			}
		}
		for (int k = 1; k < count && found; ++k) {
			// the next enclosing pair
			depth = 0;
			found = false;
			for (int steps = 0; !found && steps < 2000000; ++steps) {
				if (!retreat(doc, a)) return false;
				const std::string_view line = doc.line(a.line);
				if (a.column >= static_cast<int>(line.size())) continue;
				const char ch = line[static_cast<size_t>(a.column)];
				if (ch == close) ++depth;
				else if (ch == open) {
					if (depth == 0) found = true;
					else --depth;
				}
			}
		}
		if (!found) return false;
		TextPos b = a;
		if (!match_bracket(doc, b)) return false;
		if (around) {
			out = { a, { b.line, b.column + 1 } };
		} else {
			TextPos inner = a;
			advance(doc, inner);
			// "di{" on a block keeps the lines of the braces
			if (inner.column >= static_cast<int>(doc.line(inner.line).size()) && inner.line < b.line) inner = { inner.line + 1, 0 };
			TextPos end = b;
			if (end.line > inner.line && first_nonblank(doc.line(end.line)) == end.column) end = { end.line - 1, static_cast<int>(doc.line(end.line - 1).size()) };
			out = { inner, end };
		}
		return true;
	}

	// -----------------------------------------------------------------------
	//  Registers
	// -----------------------------------------------------------------------

	void set_register(char32_t reg, std::string text, bool linewise, bool yank) {
		if (reg == U'_') return;
		Register value{ std::move(text), linewise };
		if (reg >= U'A' && reg <= U'Z') {
			Register& r = regs_[reg - U'A' + U'a'];
			r.text += value.text;
			r.linewise = r.linewise || linewise;
			value = r;
		} else if (reg >= U'a' && reg <= U'z') {
			regs_[reg] = value;
		}
		regs_[yank ? U'0' : U'1'] = value;
		regs_[U'"'] = value;
		Rclipboard_set_text(value.text.c_str());
	}

	Register get_register(char32_t reg) {
		if (reg >= U'A' && reg <= U'Z') reg = reg - U'A' + U'a';
		if (reg == 0 || reg == U'"' || reg == U'+' || reg == U'*') {
			const Register& unnamed = regs_[U'"'];
			// the clipboard wins when another program put something newer there
			if (const char* clip = Rclipboard_get_text(); clip && *clip && unnamed.text != clip) {
				const std::string text(clip);
				return { text, !text.empty() && text.back() == '\n' };
			}
			return unnamed;
		}
		const auto it = regs_.find(reg);
		return it == regs_.end() ? Register{} : it->second;
	}

	// -----------------------------------------------------------------------
	//  Operations
	// -----------------------------------------------------------------------

	std::string get_text(Document& doc, TextPos from, TextPos to) const {
		std::string out;
		for (int l = from.line; l <= to.line; ++l) {
			const std::string_view s = doc.line(l);
			const size_t a = l == from.line ? std::min(static_cast<size_t>(from.column), s.size()) : 0;
			const size_t b = l == to.line ? std::min(static_cast<size_t>(to.column), s.size()) : s.size();
			if (b > a) out.append(s.substr(a, b - a));
			if (l < to.line) out += '\n';
		}
		return out;
	}

	// a character range [from, to) (to inclusive when `inclusive`)
	Result operate(Document& doc, char32_t reg, char32_t op, TextPos a, TextPos b, bool inclusive, bool /*from_command*/) {
		if (b < a) std::swap(a, b);
		if (inclusive) {
			const std::string_view s = doc.line(b.line);
			b.column = b.column < static_cast<int>(s.size()) ? next_col(s, b.column) : static_cast<int>(s.size());
		}
		if (op == U'>' || op == U'<') return linewise_op(doc, reg, op, a.line, b.line);
		const std::string text = get_text(doc, a, b);
		switch (op) {
		case U'y':
			set_register(reg, text, false, true);
			doc.set_cursor(a);
			return Result::Done;
		case U'd':
			if (a == b) return Result::Done;
			set_register(reg, text, false, false);
			doc.replace({ a, b }, "");
			doc.set_cursor(a);
			return Result::Changed;
		case U'c':
			set_register(reg, text, false, false);
			if (!(a == b)) doc.replace({ a, b }, "");
			doc.set_cursor(a);
			enter_insert(doc, 1);
			return Result::ChangedInsert;
		default: {
			std::string changed = text;
			for (char& ch : changed) {
				if (op == U'~') ch = is_upper_ascii(ch) ? static_cast<char>(ch + 32) : is_lower_ascii(ch) ? static_cast<char>(ch - 32) : ch;
				else if (op == 0x75 + 0x100 && is_upper_ascii(ch)) ch = static_cast<char>(ch + 32);
				else if (op == 0x55 + 0x100 && is_lower_ascii(ch)) ch = static_cast<char>(ch - 32);
			}
			if (changed != text) doc.replace({ a, b }, changed);
			doc.set_cursor(a);
			return Result::Changed;
		}
		}
	}

	Result linewise_op(Document& doc, char32_t reg, char32_t op, int first, int last) {
		const int last_line = doc.line_count() - 1;
		first = std::clamp(first, 0, last_line);
		last = std::clamp(last, first, last_line);
		const TextPos start{ first, 0 }, end{ last, static_cast<int>(doc.line(last).size()) };
		const std::string text = get_text(doc, start, end) + "\n";
		switch (op) {
		case U'y':
			set_register(reg, text, true, true);
			return Result::Done;
		case U'd': {
			set_register(reg, text, true, false);
			if (last < last_line) doc.replace({ start, { last + 1, 0 } }, "");
			else if (first > 0) doc.replace({ { first - 1, static_cast<int>(doc.line(first - 1).size()) }, end }, "");
			else doc.replace({ start, end }, "");
			const int line = std::min(first, doc.line_count() - 1);
			doc.set_cursor({ line, first_nonblank(doc.line(line)) });
			return Result::Changed;
		}
		case U'c': {
			set_register(reg, text, true, false);
			const int indent = first_nonblank(doc.line(first));
			doc.replace({ { first, indent }, end }, "");
			doc.set_cursor({ first, indent });
			enter_insert(doc, 1);
			return Result::ChangedInsert;
		}
		case U'>':
		case U'<': {
			const std::string unit = indent_unit();
			std::string out;
			for (int l = first; l <= last; ++l) {
				std::string s(doc.line(l));
				if (op == U'>') {
					if (!s.empty()) s = unit + s;
				} else {
					if (!s.empty() && s[0] == '\t') s.erase(0, 1);
					else {
						size_t k = 0;
						while (k < unit.size() && k < s.size() && s[k] == ' ') ++k;
						s.erase(0, k);
					}
				}
				out += s;
				if (l < last) out += '\n';
			}
			doc.replace({ start, end }, out);
			doc.set_cursor({ first, first_nonblank(doc.line(first)) });
			return Result::Changed;
		}
		default: return operate(doc, reg, op, start, end, false, false);
		}
	}

	Result delete_chars(Document& doc, char32_t reg, int n, bool forward) {
		const TextPos cur = doc.cursor();
		const std::string_view s = doc.line(cur.line);
		int a = cur.column, b = cur.column;
		if (forward) {
			for (int k = 0; k < n && b < static_cast<int>(s.size()); ++k) b = next_col(s, b);
		} else {
			for (int k = 0; k < n && a > 0; ++k) a = prev_col(s, a);
		}
		if (a == b) return Result::Done;
		return operate(doc, reg, U'd', { cur.line, a }, { cur.line, b }, false, true);
	}

	Result replace_chars(Document& doc, char32_t ch, int n) {
		const TextPos cur = doc.cursor();
		const std::string_view s = doc.line(cur.line);
		int b = cur.column, chars = 0;
		while (chars < n && b < static_cast<int>(s.size())) {
			b = next_col(s, b);
			++chars;
		}
		if (chars < n) return Result::Done;
		std::string out;
		for (int k = 0; k < n; ++k) out += utf8(ch);
		doc.replace({ cur, { cur.line, b } }, out);
		doc.set_cursor({ cur.line, cur.column + static_cast<int>(out.size()) - static_cast<int>(utf8(ch).size()) });
		return Result::Changed;
	}

	Result toggle_case(Document& doc, int n) {
		const TextPos cur = doc.cursor();
		const std::string_view s = doc.line(cur.line);
		int b = cur.column;
		for (int k = 0; k < n && b < static_cast<int>(s.size()); ++k) b = next_col(s, b);
		if (b == cur.column) return Result::Done;
		operate(doc, 0, U'~', cur, { cur.line, b }, false, false);
		doc.set_cursor({ cur.line, std::min(b, last_col(doc.line(cur.line))) });
		return Result::Changed;
	}

	Result join(Document& doc, int line, int count, bool spaces) {
		const int last = std::min(line + count - 1, doc.line_count() - 1);
		if (last == line) return Result::Done;
		std::string out(doc.line(line));
		int join_col = 0;
		for (int l = line + 1; l <= last; ++l) {
			std::string_view s = doc.line(l);
			if (spaces) {
				s.remove_prefix(static_cast<size_t>(first_nonblank(s)));
				while (!out.empty() && (out.back() == ' ' || out.back() == '\t')) out.pop_back();
				join_col = static_cast<int>(out.size());
				if (!out.empty() && !s.empty() && s.front() != ')') out += ' ';
			} else {
				join_col = static_cast<int>(out.size());
			}
			out += s;
		}
		doc.replace({ { line, 0 }, { last, static_cast<int>(doc.line(last).size()) } }, out);
		doc.set_cursor({ line, join_col });
		return Result::Changed;
	}

	void open_line(Document& doc, bool below) {
		const TextPos cur = doc.cursor();
		const std::string_view s = doc.line(cur.line);
		const std::string indent(s.substr(0, static_cast<size_t>(first_nonblank(s))));
		if (below) {
			doc.set_cursor({ cur.line, static_cast<int>(s.size()) });
			doc.insert("\n" + indent);
		} else {
			doc.set_cursor({ cur.line, 0 });
			doc.insert(indent + "\n");
			doc.set_cursor({ cur.line, static_cast<int>(indent.size()) });
		}
	}

	void paste(Document& doc, char32_t reg, int n, bool after) {
		const Register r = get_register(reg);
		if (r.text.empty()) return;
		const TextPos cur = doc.cursor();
		std::string text;
		for (int k = 0; k < n; ++k) text += r.text;
		if (r.linewise) {
			if (!text.empty() && text.back() != '\n') text += '\n';
			int target = after ? cur.line + 1 : cur.line;
			if (target >= doc.line_count()) {
				// after the last line: the newline goes first
				text.pop_back();
				doc.set_cursor({ doc.line_count() - 1, static_cast<int>(doc.line(doc.line_count() - 1).size()) });
				doc.insert("\n" + text);
				target = cur.line + 1;
			} else {
				doc.set_cursor({ target, 0 });
				doc.insert(text);
			}
			doc.set_cursor({ target, first_nonblank(doc.line(target)) });
		} else {
			const std::string_view s = doc.line(cur.line);
			const TextPos at{ cur.line, after && !s.empty() ? next_col(s, cur.column) : cur.column };
			doc.set_cursor(at);
			doc.insert(text);
			// on the last pasted character
			const TextPos end = doc.cursor();
			doc.set_cursor({ end.line, prev_col(doc.line(end.line), end.column) });
		}
	}

	// -----------------------------------------------------------------------
	//  Visual mode
	// -----------------------------------------------------------------------

	void enter_visual(Document& doc, Mode mode) {
		anchor_ = vcursor_ = doc.cursor();
		set_mode(mode, &doc);
		show_visual(doc);
	}

	void leave_visual(Document& doc, TextPos cursor) {
		set_mode(Mode::Normal, &doc);
		doc.set_cursor(cursor);
		clamp_normal(doc);
	}

	void show_visual(Document& doc) {
		TextPos a = std::min(anchor_, vcursor_), b = std::max(anchor_, vcursor_);
		if (mode_ == Mode::VisualLine) {
			a.column = 0;
			b.column = static_cast<int>(doc.line(b.line).size());
		} else if (mode_ == Mode::VisualBlock) {
			a.column = std::min(anchor_.column, vcursor_.column);
			b.column = std::max(anchor_.column, vcursor_.column);
			b.column = next_col(doc.line(b.line), b.column);
		} else {
			b.column = next_col(doc.line(b.line), b.column);
		}
		// the caret goes on the side of the cursor
		if (vcursor_ < anchor_) doc.select(b, a);
		else doc.select(a, b);
	}

	void move_cursor(Document& doc, TextPos p) {
		if (is_visual(mode_)) {
			vcursor_ = p;
			show_visual(doc);
		} else {
			doc.set_cursor(p);
		}
		doc.scroll_to_line(p.line);
	}

	Result run_visual(Document& doc) {
		size_t i = 0;
		char32_t reg = 0;
		if (pending_[0] == U'"') {
			if (pending_.size() < 2) return Result::Incomplete;
			reg = pending_[1];
			i = 2;
		}
		const int count1 = read_count(i);
		if (i >= pending_.size()) return Result::Incomplete;
		const char32_t c = pending_[i];
		const int n = std::max(1, count1);
		TextPos a = std::min(anchor_, vcursor_), b = std::max(anchor_, vcursor_);

		switch (c) {
		case U'v':
		case U'V':
		case kCtrlV: {
			const Mode wanted = c == U'v' ? Mode::Visual : c == U'V' ? Mode::VisualLine : Mode::VisualBlock;
			if (wanted == mode_) leave_visual(doc, vcursor_);
			else {
				set_mode(wanted, &doc);
				show_visual(doc);
			}
			return Result::Done;
		}
		case U'o':
			std::swap(anchor_, vcursor_);
			show_visual(doc);
			return Result::Done;
		case U':': {
			leave_visual(doc, a);
			open_cmdline(doc, U':');
			return Result::Done;
		}
		case U'i':
		case U'a': {
			if (i + 1 >= pending_.size()) return Result::Incomplete;
			TextRange range;
			if (text_object(doc, vcursor_, c == U'a', pending_[i + 1], n, range)) {
				anchor_ = std::min(anchor_, range.from);
				const std::string_view s = doc.line(range.to.line);
				vcursor_ = { range.to.line, range.to.column > 0 ? prev_col(s, range.to.column) : 0 };
				show_visual(doc);
			}
			return Result::Done;
		}
		case U'I':
		case U'A':
			if (mode_ == Mode::VisualBlock) {
				block_insert_ = true;
				block_append_ = c == U'A';
				block_top_ = a.line;
				block_bottom_ = b.line;
				const int left = std::min(anchor_.column, vcursor_.column), right = std::max(anchor_.column, vcursor_.column);
				block_col_ = c == U'I' ? left : next_col(doc.line(a.line), right);
				leave_visual(doc, { a.line, block_col_ });
				doc.set_cursor({ a.line, std::min(block_col_, static_cast<int>(doc.line(a.line).size())) });
				enter_insert(doc, 1);
				return Result::ChangedInsert;
			}
			leave_visual(doc, c == U'I' ? a : TextPos{ b.line, next_col(doc.line(b.line), b.column) });
			if (c == U'A') doc.set_cursor({ b.line, next_col(doc.line(b.line), b.column) });
			enter_insert(doc, 1);
			return Result::ChangedInsert;
		default: break;
		}

		// operators on the selection
		const std::u32string_view ops = U"dxXcsyYDC><~uUJpPr";
		if (ops.find(c) != std::u32string_view::npos) {
			if (c == U'r' && i + 1 >= pending_.size()) return Result::Incomplete;
			const Mode mode = mode_;
			set_mode(Mode::Normal, &doc);
			doc.set_cursor(a);
			const bool lines = mode == Mode::VisualLine || c == U'X' || c == U'Y' || c == U'D' || c == U'C';
			if (mode == Mode::VisualBlock && (c == U'd' || c == U'x' || c == U'c' || c == U's' || c == U'y')) return block_op(doc, reg, c, a, b);
			char32_t op = c;
			if (c == U'x' || c == U'X' || c == U'D') op = U'd';
			else if (c == U's' || c == U'C') op = U'c';
			else if (c == U'Y') op = U'y';
			else if (c == U'u') op = 0x75 + 0x100;
			else if (c == U'U') op = 0x55 + 0x100;
			if (c == U'J') return join(doc, a.line, std::max(2, b.line - a.line + 1), true);
			if (c == U'p' || c == U'P') {
				const Register r = get_register(reg);
				if (lines) linewise_op(doc, U'_', U'd', a.line, b.line);
				else operate(doc, U'_', U'd', a, b, true, false);
				regs_[U'"'] = r;
				// the selection is gone: what replaces it goes where it was
				paste(doc, reg, 1, false);
				return Result::Changed;
			}
			if (c == U'r') {
				std::string out;
				const std::string text = lines ? get_text(doc, { a.line, 0 }, { b.line, static_cast<int>(doc.line(b.line).size()) })
					: get_text(doc, a, { b.line, next_col(doc.line(b.line), b.column) });
				const std::string with = utf8(pending_[i + 1]);
				for (size_t k = 0; k < text.size(); k = static_cast<size_t>(next_col(text, static_cast<int>(k)))) out += text[k] == '\n' ? std::string("\n") : with;
				const TextPos end = lines ? TextPos{ b.line, static_cast<int>(doc.line(b.line).size()) } : TextPos{ b.line, next_col(doc.line(b.line), b.column) };
				doc.replace({ lines ? TextPos{ a.line, 0 } : a, end }, out);
				doc.set_cursor(a);
				return Result::Changed;
			}
			if (lines) return linewise_op(doc, reg, op, a.line, b.line);
			return operate(doc, reg, op, a, b, true, false);
		}

		// a motion moves the free end
		size_t j = i;
		Motion m;
		if (c == U'/' || c == U'?') {
			open_cmdline(doc, c);
			return Result::Done;
		}
		const Result r = parse_motion(j, m);
		if (r == Result::Incomplete) return r;
		if (r != Result::Done) return Result::Done;
		const MotionResult mr = eval_motion(doc, vcursor_, m, count1, 0);
		if (mr.ok) {
			vcursor_ = mr.pos;
			const std::string_view s = doc.line(vcursor_.line);
			if (!s.empty() && vcursor_.column >= static_cast<int>(s.size())) vcursor_.column = last_col(s);
			if (!mr.vertical) want_col_ = m.m == U'$' ? INT_MAX : vcursor_.column;
			show_visual(doc);
			doc.scroll_to_line(vcursor_.line);
		}
		return Result::Done;
	}

	Result block_op(Document& doc, char32_t reg, char32_t c, TextPos a, TextPos b) {
		const int left = std::min(anchor_.column, vcursor_.column);
		const int right = std::max(anchor_.column, vcursor_.column);
		std::string yanked, rebuilt;
		for (int l = a.line; l <= b.line; ++l) {
			const std::string_view s = doc.line(l);
			const int x0 = std::min(left, static_cast<int>(s.size()));
			const int end = right < static_cast<int>(s.size()) ? next_col(s, right) : static_cast<int>(s.size());
			yanked += std::string(s.substr(static_cast<size_t>(x0), static_cast<size_t>(std::max(0, end - x0)))) + "\n";
			rebuilt += std::string(s.substr(0, static_cast<size_t>(x0))) + std::string(s.substr(static_cast<size_t>(std::max(x0, end))));
			if (l < b.line) rebuilt += '\n';
		}
		set_register(reg, yanked, false, c == U'y');
		if (c == U'y') {
			doc.set_cursor({ a.line, left });
			return Result::Done;
		}
		doc.replace({ { a.line, 0 }, { b.line, static_cast<int>(doc.line(b.line).size()) } }, rebuilt);
		doc.set_cursor({ a.line, std::min(left, static_cast<int>(doc.line(a.line).size())) });
		if (c == U'c' || c == U's') {
			block_insert_ = true;
			block_append_ = false;
			block_top_ = a.line;
			block_bottom_ = b.line;
			block_col_ = left;
			enter_insert(doc, 1);
			return Result::ChangedInsert;
		}
		return Result::Changed;
	}

	// -----------------------------------------------------------------------
	//  Repeat and macros
	// -----------------------------------------------------------------------

	void replay(Document& doc, const std::vector<VimKey>& keys) {
		++replaying_;
		for (const VimKey& k : keys) process(doc, k, false);
		flush(doc);
		--replaying_;
	}

	void repeat_change(Document& doc, int n) {
		if (last_change_.empty() || replaying_dot_) return;
		const std::vector<VimKey> keys = last_change_;
		replaying_dot_ = true;
		const std::u32string saved = pending_;
		pending_.clear();
		for (int k = 0; k < n; ++k) replay(doc, keys);
		if (mode_ == Mode::Insert || mode_ == Mode::Replace) {
			// a change that ended without Esc
			flush(doc);
			finish_insert(doc);
		}
		pending_ = saved;
		replaying_dot_ = false;
	}

	void play_macro(Document& doc, char32_t reg, int n) {
		const auto it = macros_.find(reg);
		if (it == macros_.end() || macro_depth_ >= 8) return;
		last_macro_ = reg;
		const std::vector<VimKey> keys = it->second;
		++macro_depth_;
		// the keys are replayed after this command finishes parsing
		const std::u32string saved = pending_;
		pending_.clear();
		for (int k = 0; k < n; ++k) {
			for (const VimKey& key : keys) {
				if (++macro_budget_ > 200000) break;
				process(doc, key, false);
			}
			flush(doc);
		}
		if (mode_ == Mode::Insert || mode_ == Mode::Replace) finish_insert(doc);
		pending_ = saved;
		--macro_depth_;
		if (macro_depth_ == 0) macro_budget_ = 0;
	}

	EditorApp& app_;
	Mode mode_ = Mode::Normal;
	std::u32string pending_;
	std::vector<VimKey> cmd_keys_, last_change_, insert_keys_, macro_buf_;
	std::unordered_map<char32_t, std::vector<VimKey>> macros_;
	std::unordered_map<char32_t, Register> regs_;
	bool dot_pending_ = false;
	bool replaying_dot_ = false;
	bool insert_replay_ = false;
	bool repeating_find_ = false;
	int replaying_ = 0;
	int insert_repeat_ = 1;
	char32_t macro_recording_ = 0, last_macro_ = 0;
	int macro_depth_ = 0, macro_budget_ = 0;
	std::string typed_; // replayed insert text, inserted at once
	TextPos anchor_, vcursor_;
	int want_col_ = 0;
	Motion last_find_;
	std::string last_search_;
	bool search_forward_ = true;
	char32_t cmdline_kind_ = U':';
	std::string cmdline_;
	bool block_insert_ = false, block_append_ = false;
	int block_top_ = 0, block_bottom_ = 0, block_col_ = 0;
};

} // namespace

std::unique_ptr<KeymapLayer> make_vim_layer(EditorApp& app) { return std::make_unique<VimLayer>(app); }

} // namespace ed
