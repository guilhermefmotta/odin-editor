#include "git/change_gutter.hpp"

#include "app/editor_app.hpp"
#include "core/files.hpp"
#include "core/raven.hpp"
#include "editor/document.hpp"
#include "editor/document_manager.hpp"
#include "git/git.hpp"

#include <algorithm>
#include <string_view>

namespace ed {

namespace {

// the colors of the design: emerald added, the accent for modified, red removed
constexpr uint32_t kAdded = (uint32_t{ R_LINE_MARK_BAR } << 24) | 0x34D399u;
constexpr uint32_t kModified = (uint32_t{ R_LINE_MARK_BAR } << 24) | 0x38BDF8u;
constexpr uint32_t kRemoved = (uint32_t{ R_LINE_MARK_REMOVED } << 24) | 0xF87171u;

// beyond this many differences the middle is simply "modified" (a rewritten file)
constexpr int kMaxEdits = 4000;

std::vector<std::string_view> split_lines(std::string_view text) {
	std::vector<std::string_view> lines;
	size_t start = 0;
	while (true) {
		const size_t end = text.find('\n', start);
		std::string_view line = text.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start);
		if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
		lines.push_back(line);
		if (end == std::string_view::npos) break;
		start = end + 1;
	}
	return lines;
}

std::vector<std::string> split_owned(std::string_view text) {
	std::vector<std::string> out;
	for (std::string_view l : split_lines(text)) out.emplace_back(l);
	if (!out.empty() && out.back().empty()) out.pop_back(); // the final newline is not a line
	return out;
}

enum class Op : char { Keep, Delete, Insert };

// Myers' O((N+M)D) shortest edit script between a and b; false when it needs more than max_d edits
template <typename A, typename B>
bool myers(const A& a, const B& b, int max_d, std::vector<Op>& script) {
	const int n = static_cast<int>(a.size()), m = static_cast<int>(b.size());
	const int max = std::min(n + m, max_d);
	const int offset = max + 1;
	std::vector<int> v(static_cast<size_t>(2 * max + 3), 0);
	std::vector<std::vector<int>> trace;
	int found = -1;
	for (int d = 0; d <= max && found < 0; ++d) {
		trace.push_back(v);
		for (int k = -d; k <= d; k += 2) {
			int x;
			if (k == -d || (k != d && v[static_cast<size_t>(offset + k - 1)] < v[static_cast<size_t>(offset + k + 1)])) x = v[static_cast<size_t>(offset + k + 1)];
			else x = v[static_cast<size_t>(offset + k - 1)] + 1;
			int y = x - k;
			while (x < n && y < m && a[static_cast<size_t>(x)] == b[static_cast<size_t>(y)]) {
				++x;
				++y;
			}
			v[static_cast<size_t>(offset + k)] = x;
			if (x >= n && y >= m) {
				found = d;
				break;
			}
		}
	}
	if (found < 0) return false;
	// walk back through the trace
	script.clear();
	int x = n, y = m;
	for (int d = found; d > 0; --d) {
		const std::vector<int>& pv = trace[static_cast<size_t>(d)];
		const int k = x - y;
		int prev_k;
		if (k == -d || (k != d && pv[static_cast<size_t>(offset + k - 1)] < pv[static_cast<size_t>(offset + k + 1)])) prev_k = k + 1;
		else prev_k = k - 1;
		const int prev_x = pv[static_cast<size_t>(offset + prev_k)];
		const int prev_y = prev_x - prev_k;
		while (x > prev_x && y > prev_y) {
			script.push_back(Op::Keep);
			--x;
			--y;
		}
		script.push_back(x == prev_x ? Op::Insert : Op::Delete);
		x = prev_x;
		y = prev_y;
	}
	while (x > 0 && y > 0) {
		script.push_back(Op::Keep);
		--x;
		--y;
	}
	std::reverse(script.begin(), script.end());
	return true;
}

} // namespace

std::vector<uint32_t> ChangeGutter::compute(const std::vector<std::string>& base, const std::string& current) {
	std::vector<std::string_view> now = split_lines(current);
	if (now.size() > 1 && now.back().empty()) now.pop_back();
	const size_t count = split_lines(current).size(); // the editor's line count (a final empty line included)
	std::vector<uint32_t> marks(count, 0);
	if (now.size() == 1 && now[0].empty() && base.empty()) return marks;

	// common prefix and suffix: an edit usually touches a few lines of a long file
	size_t prefix = 0;
	while (prefix < base.size() && prefix < now.size() && base[prefix] == now[prefix]) ++prefix;
	size_t suffix = 0;
	while (suffix < base.size() - prefix && suffix < now.size() - prefix &&
		base[base.size() - 1 - suffix] == now[now.size() - 1 - suffix])
		++suffix;
	const std::vector<std::string_view> a(base.begin() + static_cast<std::ptrdiff_t>(prefix), base.end() - static_cast<std::ptrdiff_t>(suffix));
	const std::vector<std::string_view> b(now.begin() + static_cast<std::ptrdiff_t>(prefix), now.end() - static_cast<std::ptrdiff_t>(suffix));
	if (a.empty() && b.empty()) return marks;

	auto mark_removed = [&](size_t line) {
		if (marks.empty()) return;
		line = std::min(line, marks.size() - 1);
		if (!marks[line]) marks[line] = kRemoved;
	};
	std::vector<Op> script;
	if (!myers(a, b, kMaxEdits, script)) {
		for (size_t i = 0; i < b.size(); ++i) marks[prefix + i] = kModified;
		if (b.empty()) mark_removed(prefix);
		return marks;
	}
	// hunks: deletions and insertions between kept lines
	size_t line = prefix; // in the current text
	size_t i = 0;
	while (i < script.size()) {
		if (script[i] == Op::Keep) {
			++line;
			++i;
			continue;
		}
		size_t deleted = 0, inserted = 0;
		while (i < script.size() && script[i] != Op::Keep) {
			(script[i] == Op::Delete ? deleted : inserted)++;
			++i;
		}
		const size_t modified = std::min(deleted, inserted);
		for (size_t k = 0; k < inserted && line + k < marks.size(); ++k) marks[line + k] = k < modified ? kModified : kAdded;
		// more lines went than came: a wedge where the extra ones were
		if (deleted > inserted) mark_removed(line + inserted);
		line += inserted;
	}
	return marks;
}

ChangeGutter::ChangeGutter(EditorApp& app, Git& git) : app_(app), git_(git) {}

ChangeGutter::~ChangeGutter() { *alive_ = false; }

void ChangeGutter::reset() {
	for (auto& [editor, state] : states_) {
		if (Rwidget_is_valid(editor)) Rtext_editor_set_line_marks(editor, nullptr, 0);
	}
	states_.clear();
	head_.clear();
}

void ChangeGutter::on_status() {
	if (!git_.in_repo() || asking_head_) return;
	asking_head_ = true;
	git_.run({ "rev-parse", "--verify", "-q", "HEAD" }, [this, alive = alive_](const ProcessResult& r) {
		if (!*alive) return;
		asking_head_ = false;
		std::string head = r.exit_code == 0 ? r.out.substr(0, r.out.find('\n')) : std::string();
		const bool moved = head != head_;
		head_ = std::move(head);
		// drop states of closed tabs; reread every base when HEAD moved
		for (auto it = states_.begin(); it != states_.end();) {
			if (!app_.docs().find_editor(it->first)) it = states_.erase(it);
			else {
				if (moved) it->second.base.reset();
				++it;
			}
		}
		for (const auto& doc : app_.docs().all()) document_changed(*doc);
	});
}

void ChangeGutter::document_changed(Document& doc) {
	if (doc.untitled() || !git_.in_repo()) return;
	const std::string relative = files::relative_to(doc.path(), git_.repo_root());
	if (relative.empty() || relative.front() == '/' || relative.starts_with("..") || relative.find(':') != std::string::npos) return;
	State& state = states_[doc.editor()];
	if (state.relative != relative) {
		state = State{};
		state.relative = relative;
	}
	if (!state.base) {
		load_base(doc.editor(), state);
		return; // the diff follows the read
	}
	diff(doc.editor(), state);
}

void ChangeGutter::load_base(Rid editor, State& state) {
	if (state.loading) return;
	state.loading = true;
	const std::string relative = state.relative;
	// a file with no HEAD version and no status entry is ignored: no marks then
	const char status = [&] {
		for (const auto& e : git_.status().entries) {
			if (e.path == relative) return e.badge();
		}
		return '\0';
	}();
	git_.run({ "show", "HEAD:" + relative }, [this, alive = alive_, editor, relative, status](const ProcessResult& r) {
		if (!*alive) return;
		const auto it = states_.find(editor);
		if (it == states_.end() || it->second.relative != relative) return;
		State& s = it->second;
		s.loading = false;
		if (r.exit_code == 0) {
			s.untracked = false;
			s.base = std::make_shared<const std::vector<std::string>>(split_owned(r.out));
		} else {
			s.untracked = status == 'U' || status == 'A';
			s.base = std::make_shared<const std::vector<std::string>>();
			if (!s.untracked) {
				if (Rwidget_is_valid(editor)) Rtext_editor_set_line_marks(editor, nullptr, 0);
				return;
			}
		}
		diff(editor, s);
	});
}

void ChangeGutter::diff(Rid editor, State& state) {
	Document* doc = app_.docs().find_editor(editor);
	if (!doc || !state.base) return;
	if (!state.untracked && state.base->empty() && state.relative.empty()) return;
	const int generation = ++state.generation;
	run_async([this, alive = alive_, editor, generation, base = state.base, text = std::string(doc->text())] {
		auto marks = std::make_shared<std::vector<uint32_t>>(compute(*base, text));
		post_ui([this, alive, editor, generation, marks] {
			if (!*alive) return;
			const auto it = states_.find(editor);
			if (it == states_.end() || it->second.generation != generation || !Rwidget_is_valid(editor)) return;
			const bool any = std::any_of(marks->begin(), marks->end(), [](uint32_t m) { return m != 0; });
			Rtext_editor_set_line_marks(editor, any ? marks->data() : nullptr, any ? static_cast<int>(marks->size()) : 0);
		});
	});
}

} // namespace ed
