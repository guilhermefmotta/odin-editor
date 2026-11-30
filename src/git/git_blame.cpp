#include "git/git_blame.hpp"

#include "app/editor_app.hpp"
#include "core/files.hpp"
#include "core/raven.hpp"
#include "editor/document_manager.hpp"
#include "git/git.hpp"
#include "git/git_history.hpp"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <format>
#include <functional>
#include <string_view>
#include <vector>

namespace ed {

namespace {

constexpr int kColumnChars = 30;

bool uncommitted(const std::string& hash) { return hash.find_first_not_of('0') == std::string::npos; }

std::string date_of(long long time) {
	if (time <= 0) return "          ";
	const std::time_t t = static_cast<std::time_t>(time);
	char buffer[16] = {};
	if (const std::tm* tm = std::localtime(&t)) std::strftime(buffer, sizeof(buffer), "%Y-%m-%d", tm);
	return buffer;
}

// at most `width` characters (UTF-8 aware enough for names: cuts on a code point)
std::string clip(std::string_view text, size_t width) {
	size_t chars = 0, i = 0;
	while (i < text.size() && chars < width) {
		const unsigned char c = static_cast<unsigned char>(text[i]);
		i += c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
		++chars;
	}
	std::string out(text.substr(0, std::min(i, text.size())));
	out.append(width > chars ? width - chars : 0, ' ');
	return out;
}

// recent changes stand out: cyan this week, violet this quarter, slate this year, then the dim text color
uint32_t age_color(long long time, long long now) {
	const long long days = (now - time) / 86400;
	if (days < 7) return 0x7DD3FC;
	if (days < 90) return 0xA5B4FC;
	if (days < 365) return 0x94A3B8;
	return 0;
}

} // namespace

void GitBlame::toggle() {
	Document* doc = app_.docs().current();
	if (!doc) return;
	if (const auto it = states_.find(doc->editor()); it != states_.end()) {
		states_.erase(it);
		Rtext_editor_set_line_annotations(doc->editor(), nullptr, nullptr, 0, 0);
		app_.status("Blame off.");
		return;
	}
	if (doc->untitled() || !git_.in_repo()) {
		app_.status("Blame: the file is not in a repository.");
		return;
	}
	states_[doc->editor()] = {};
	app_.status("Blame of {}...", doc->name());
	load(*doc);
}

void GitBlame::reset() {
	for (const auto& [editor, state] : states_) {
		if (app_.docs().find_editor(editor)) Rtext_editor_set_line_annotations(editor, nullptr, nullptr, 0, 0);
	}
	states_.clear();
}

void GitBlame::on_status() {
	if (states_.empty()) return;
	if (!git_.in_repo()) {
		reset();
		return;
	}
	// closed documents leave; the others are blamed again (HEAD or the text may have moved)
	for (auto it = states_.begin(); it != states_.end();) {
		Document* doc = app_.docs().find_editor(it->first);
		if (!doc) {
			it = states_.erase(it);
			continue;
		}
		load(*doc);
		++it;
	}
}

void GitBlame::load(Document& doc) {
	State& state = states_[doc.editor()];
	if (state.pending) {
		state.again = true; // one run at a time per document
		return;
	}
	const std::string path = files::relative_to(doc.path(), git_.repo_root());
	if (path.empty() || path.starts_with("..")) return;
	state.pending = true;
	std::string text(doc.text());
	state.text_hash = std::hash<std::string>{}(text);
	const Rid editor = doc.editor();
	std::weak_ptr<bool> alive = alive_;
	// the buffer, not the file: unsaved lines are "not committed"
	git_.run({ "blame", "--porcelain", "--contents", "-", "--", path }, [this, editor, alive](const ProcessResult& r) {
		auto it = states_.find(editor);
		if (it == states_.end()) return; // turned off meanwhile
		if (r.exit_code != 0) {
			it->second.pending = false;
			std::string message = r.err.substr(0, r.err.find('\n'));
			app_.status("Blame: {}", message.empty() ? std::string("not available") : message);
			return;
		}
		// parsing a big file's blame takes a few milliseconds: off the UI thread
		auto output = std::make_shared<std::string>(r.out);
		run_async([this, editor, alive, output] {
			auto blame = std::make_shared<gitmodel::FileBlame>(gitmodel::parse_blame(*output));
			post_ui([this, editor, alive, blame] {
				if (alive.expired()) return;
				auto found = states_.find(editor);
				if (found == states_.end()) return;
				if (!app_.docs().find_editor(editor)) {
					states_.erase(found); // the document was closed
					return;
				}
				State& s = found->second;
				s.pending = false;
				s.blame = blame;
				apply(editor, *blame);
				if (s.announce) {
					s.announce = false;
					app_.status("Blame on: {} commits ({} turns it off).", blame->commits.size(), [this] { const std::string k = app_.commands().shortcut("git.blame_toggle"); return k.empty() ? std::string("Git: Toggle Blame") : k; }());
				}
				if (s.again) {
					s.again = false;
					if (Document* d = app_.docs().find_editor(editor)) load(*d);
				}
			});
		});
	}, std::move(text));
}

void GitBlame::apply(Rid editor, const gitmodel::FileBlame& blame) {
	const long long now = static_cast<long long>(std::time(nullptr));
	const size_t count = blame.line_commit.size();
	std::vector<std::string> texts(count);
	std::vector<uint32_t> colors(count, 0);
	// one label per run of lines from the same commit: the column reads like paragraphs
	uint32_t previous = UINT32_MAX;
	for (size_t line = 0; line < count; ++line) {
		const uint32_t index = blame.line_commit[line];
		if (index == previous || index >= blame.commits.size()) continue;
		previous = index;
		const gitmodel::BlameEntry& e = blame.commits[index];
		if (uncommitted(e.hash)) {
			texts[line] = "Not committed yet";
			colors[line] = 0xFBBF24;
		} else {
			texts[line] = std::format("{} {} {}", date_of(e.time), clip(e.author, 11), e.hash.substr(0, 7));
			colors[line] = age_color(e.time, now);
		}
	}
	std::vector<const char*> pointers(count);
	for (size_t i = 0; i < count; ++i) pointers[i] = texts[i].c_str();
	Rtext_editor_set_line_annotations(editor, pointers.data(), colors.data(), static_cast<int>(count), kColumnChars);
}

const gitmodel::BlameEntry* GitBlame::entry_at_cursor() const {
	Document* doc = app_.docs().current();
	if (!doc) return nullptr;
	const auto it = states_.find(doc->editor());
	if (it == states_.end() || !it->second.blame) return nullptr;
	const auto& blame = *it->second.blame;
	const size_t line = static_cast<size_t>(doc->cursor().line);
	if (line >= blame.line_commit.size() || blame.line_commit[line] >= blame.commits.size()) return nullptr;
	return &blame.commits[blame.line_commit[line]];
}

void GitBlame::show_line_details() {
	if (const gitmodel::BlameEntry* e = entry_at_cursor()) {
		if (uncommitted(e->hash)) app_.status("Ln {}: not committed yet", app_.docs().current()->cursor().line + 1);
		else app_.status("Ln {}: {} · {} · {} — {}", app_.docs().current()->cursor().line + 1, e->author, date_of(e->time), e->hash.substr(0, 8), e->summary);
		return;
	}
	git_.blame_current_line(); // blame is off: ask git for this line
}

void GitBlame::open_line_commit() {
	const gitmodel::BlameEntry* e = entry_at_cursor();
	if (!e) {
		app_.status("Turn blame on first ({}).", [this] { const std::string k = app_.commands().shortcut("git.blame_toggle"); return k.empty() ? std::string("Git: Toggle Blame") : k; }());
		return;
	}
	if (uncommitted(e->hash)) {
		app_.status("This line is not committed yet.");
		return;
	}
	git_.history().open_commit(e->hash);
}

} // namespace ed
