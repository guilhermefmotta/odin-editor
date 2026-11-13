#include "git/merge_doc.hpp"

#include <algorithm>

namespace ed::merge {

namespace {

bool starts_with(std::string_view s, std::string_view prefix) { return s.substr(0, prefix.size()) == prefix; }

std::string_view trim(std::string_view s) {
	while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
	while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.remove_suffix(1);
	return s;
}

// CodeMirror's mapPos for one change "replace [cf, ct) with `ins` bytes".
// assoc < 0 sticks to the left of inserted text, assoc > 0 to the right.
size_t map_pos(size_t pos, int assoc, size_t cf, size_t ct, size_t ins) {
	if (pos < cf) return pos;
	if (pos > ct) return pos + ins - (ct - cf);
	if (cf == ct) return assoc < 0 ? cf : cf + ins; // a pure insertion at pos
	if (pos == ct) return cf + ins;
	if (pos == cf) return cf;
	return assoc < 0 ? cf : cf + ins;
}

} // namespace

bool has_markers(std::string_view text) {
	while (!text.empty()) {
		if (starts_with(text, "<<<<<<<") || starts_with(text, ">>>>>>>")) return true;
		const size_t nl = text.find('\n');
		if (nl == std::string_view::npos) break;
		text.remove_prefix(nl + 1);
	}
	return false;
}

void MergeDoc::init(std::string merged) {
	*this = MergeDoc();
	text_ = std::move(merged);
	enum class State { None, Ours, Base, Theirs };
	State state = State::None;
	std::array<std::vector<std::string_view>, 2> current;
	std::vector<std::string_view> pending; // the lines of an open block, markers included
	std::array<int, 2> side_line{};
	std::array<std::string, 2> labels;
	size_t block_from = 0;
	auto add_side_line = [&](size_t side, std::string_view line) {
		side_text_[side] += line;
		side_text_[side] += '\n';
		++side_line[side];
	};

	const std::string_view s = text_;
	size_t pos = 0;
	while (pos < s.size()) {
		const size_t nl = s.find('\n', pos);
		const size_t line_len = (nl == std::string_view::npos ? s.size() : nl + 1) - pos;
		const std::string_view line = s.substr(pos, nl == std::string_view::npos ? s.size() - pos : nl - pos);
		if (state == State::None && starts_with(line, "<<<<<<<")) {
			state = State::Ours;
			block_from = pos;
			current[0].clear();
			current[1].clear();
			pending.assign(1, line);
			labels[0] = std::string(trim(line.substr(7)));
		} else if (state == State::Ours && starts_with(line, "|||||||")) {
			state = State::Base;
			pending.push_back(line);
		} else if ((state == State::Ours || state == State::Base) && starts_with(line, "=======")) {
			state = State::Theirs;
			pending.push_back(line);
		} else if (state == State::Theirs && starts_with(line, ">>>>>>>")) {
			labels[1] = std::string(trim(line.substr(7)));
			Conflict c;
			for (size_t side = 0; side < 2; ++side) {
				std::string joined;
				for (size_t k = 0; k < current[side].size(); ++k) {
					if (k) joined += '\n';
					joined += current[side][k];
				}
				c.text[side] = std::move(joined);
				c.lines[side] = static_cast<int>(current[side].size());
				c.start[side] = side_line[side];
				c.label[side] = labels[side];
				for (std::string_view l : current[side]) add_side_line(side, l);
			}
			conflicts_.push_back(std::move(c));
			blocks_.push_back({ block_from, pos + line_len });
			sides_.push_back({ SideState::Pending, SideState::Pending });
			state = State::None;
		} else if (state == State::Ours) {
			current[0].push_back(line);
			pending.push_back(line);
		} else if (state == State::Base) {
			pending.push_back(line);
		} else if (state == State::Theirs) {
			current[1].push_back(line);
			pending.push_back(line);
		} else {
			add_side_line(0, line);
			add_side_line(1, line);
		}
		pos += line_len;
	}
	// an unterminated block is just text
	if (state != State::None) {
		for (std::string_view l : pending) {
			add_side_line(0, l);
			add_side_line(1, l);
		}
	}
	// the side panes end like the merged file (no phantom empty last line)
	if (!text_.empty() && text_.back() != '\n') {
		for (auto& side : side_text_) {
			if (!side.empty()) side.pop_back();
		}
	}
}

std::string_view MergeDoc::block_text(int i) const {
	const Block b = blocks_[static_cast<size_t>(i)];
	return std::string_view(text_).substr(b.from, b.to - b.from);
}

Status MergeDoc::status(int i) const {
	if (has_markers(block_text(i))) return Status::Unresolved;
	const auto& s = sides_[static_cast<size_t>(i)];
	const bool o = s[0] == SideState::Applied, t = s[1] == SideState::Applied;
	if (o && t) return Status::Both;
	if (o) return Status::Ours;
	if (t) return Status::Theirs;
	return Status::Manual;
}

int MergeDoc::resolved_count() const {
	int n = 0;
	for (int i = 0; i < count(); ++i) n += status(i) != Status::Unresolved ? 1 : 0;
	return n;
}

int MergeDoc::next_unresolved(int from, int dir) const {
	const int n = count();
	for (int k = 1; k <= n; ++k) {
		const int i = ((from + dir * k) % n + n) % n;
		if (status(i) == Status::Unresolved) return i;
	}
	return -1;
}

int MergeDoc::conflict_at(size_t pos) const {
	for (int i = 0; i < count(); ++i) {
		if (pos < blocks_[static_cast<size_t>(i)].to || (pos == blocks_[static_cast<size_t>(i)].to && pos == blocks_[static_cast<size_t>(i)].from)) return i;
	}
	return count() > 0 ? count() - 1 : -1;
}

std::vector<Change> MergeDoc::take_changes() {
	std::vector<Change> out;
	out.swap(changes_);
	return out;
}

void MergeDoc::apply(size_t from, size_t to, std::string_view insert, bool grow) {
	text_.replace(from, to - from, insert);
	for (Block& b : blocks_) {
		const size_t f = map_pos(b.from, grow ? -1 : 1, from, to, insert.size());
		const size_t t = map_pos(b.to, grow ? 1 : -1, from, to, insert.size());
		b = { f, std::max(f, t) };
	}
}

void MergeDoc::edit(size_t from, size_t to, std::string_view insert) {
	from = std::min(from, text_.size());
	to = std::clamp(to, from, text_.size());
	if (from == to && insert.empty()) return;
	changes_.push_back({ from, to, std::string(insert) });
	apply(from, to, insert, true);
	sync_sides();
}

void MergeDoc::sync_sides() {
	for (int i = 0; i < count(); ++i) {
		if (has_markers(block_text(i))) sides_[static_cast<size_t>(i)] = { SideState::Pending, SideState::Pending };
	}
}

void MergeDoc::apply_side(int i, Side side) {
	const size_t s = static_cast<size_t>(side);
	const Block b = blocks_[static_cast<size_t>(i)];
	const Conflict& c = conflicts_[static_cast<size_t>(i)];
	const std::string text = c.lines[s] == 0 ? std::string() : c.text[s];
	const std::string_view block = block_text(i);
	const bool ends_with_newline = !block.empty() && block.back() == '\n';
	if (has_markers(block)) {
		edit(b.from, b.to, text.empty() || !ends_with_newline ? text : text + "\n");
	} else if (c.lines[s] > 0) {
		std::string insert;
		if (ends_with_newline) insert = text + "\n";
		else if (!block.empty()) insert = "\n" + text;
		else if (b.to < text_.size()) insert = text + "\n";
		else if (b.from > 0 && text_[b.from - 1] != '\n') insert = "\n" + text;
		else insert = text;
		edit(b.to, b.to, insert);
	}
}

bool MergeDoc::handle_side(int i, Side side, bool accept) {
	if (i < 0 || i >= count()) return false;
	auto& state = sides_[static_cast<size_t>(i)][static_cast<size_t>(side)];
	if (state != SideState::Pending) return false;
	const bool unresolved = has_markers(block_text(i));
	if (accept) {
		apply_side(i, side);
	} else if (unresolved) {
		const Block b = blocks_[static_cast<size_t>(i)];
		edit(b.from, b.to, "");
	}
	// (edit may have reset the states through sync_sides: decide after it)
	sides_[static_cast<size_t>(i)][static_cast<size_t>(side)] = accept ? SideState::Applied : SideState::Ignored;
	return true;
}

int MergeDoc::accept_all(Side side) {
	int n = 0;
	for (int i = 0; i < count(); ++i) {
		if (status(i) != Status::Unresolved) continue;
		handle_side(i, side, true);
		++n;
	}
	return n;
}

void MergeDoc::sync_to(std::string_view new_text) {
	if (new_text == text_) return;
	const size_t shortest = std::min(text_.size(), new_text.size());
	size_t prefix = 0;
	while (prefix < shortest && text_[prefix] == new_text[prefix]) ++prefix;
	size_t suffix = 0;
	while (suffix < shortest - prefix && text_[text_.size() - 1 - suffix] == new_text[new_text.size() - 1 - suffix]) ++suffix;
	apply(prefix, text_.size() - suffix, new_text.substr(prefix, new_text.size() - suffix - prefix), false);
	sync_sides();
}

int MergeDoc::line_of(size_t pos) const {
	pos = std::min(pos, text_.size());
	return static_cast<int>(std::count(text_.begin(), text_.begin() + static_cast<std::ptrdiff_t>(pos), '\n'));
}

} // namespace ed::merge
