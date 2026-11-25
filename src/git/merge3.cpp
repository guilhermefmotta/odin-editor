#include "git/merge3.hpp"

#include <algorithm>
#include <functional>

namespace ed::merge3 {

bool Chunk::resolved() const {
	if (edited) return true;
	const State o = state[0], t = state[1];
	if (o == State::Applied || t == State::Applied) return true;
	// nothing applied: every changed side ignored
	return (o == State::None || o == State::Ignored) && (t == State::None || t == State::Ignored);
}

std::vector<std::string> split_lines(std::string_view text, bool* final_newline, bool* crlf) {
	std::vector<std::string> lines;
	if (crlf) *crlf = text.find("\r\n") != std::string_view::npos;
	size_t pos = 0;
	while (pos < text.size()) {
		size_t nl = text.find('\n', pos);
		if (nl == std::string_view::npos) {
			lines.emplace_back(text.substr(pos));
			if (final_newline) *final_newline = false;
			return lines;
		}
		std::string_view line = text.substr(pos, nl - pos);
		if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
		lines.emplace_back(line);
		pos = nl + 1;
	}
	if (final_newline) *final_newline = true;
	return lines;
}

// Myers' shortest edit script on lines (hashed), common prefix and suffix trimmed first.
std::vector<Hunk> diff_lines(const std::vector<std::string>& a, const std::vector<std::string>& b) {
	const int n0 = static_cast<int>(a.size()), m0 = static_cast<int>(b.size());
	int prefix = 0;
	while (prefix < n0 && prefix < m0 && a[static_cast<size_t>(prefix)] == b[static_cast<size_t>(prefix)]) ++prefix;
	int suffix = 0;
	while (suffix < n0 - prefix && suffix < m0 - prefix &&
		a[static_cast<size_t>(n0 - 1 - suffix)] == b[static_cast<size_t>(m0 - 1 - suffix)])
		++suffix;
	const int n = n0 - prefix - suffix, m = m0 - prefix - suffix;
	std::vector<Hunk> hunks;
	if (n == 0 && m == 0) return hunks;
	if (n == 0 || m == 0) {
		hunks.push_back({ { prefix, prefix + n }, { prefix, prefix + m } });
		return hunks;
	}
	std::hash<std::string> hash;
	std::vector<size_t> ha(static_cast<size_t>(n)), hb(static_cast<size_t>(m));
	for (int i = 0; i < n; ++i) ha[static_cast<size_t>(i)] = hash(a[static_cast<size_t>(prefix + i)]);
	for (int j = 0; j < m; ++j) hb[static_cast<size_t>(j)] = hash(b[static_cast<size_t>(prefix + j)]);
	auto equal = [&](int i, int j) {
		return ha[static_cast<size_t>(i)] == hb[static_cast<size_t>(j)] && a[static_cast<size_t>(prefix + i)] == b[static_cast<size_t>(prefix + j)];
	};
	const int max = n + m;
	const int offset = max + 1;
	std::vector<int> v(static_cast<size_t>(2 * max + 3), 0);
	std::vector<std::vector<int>> trace;
	// too different (huge files): one replacement, still correct
	constexpr int kMaxD = 20000;
	int found = -1;
	for (int d = 0; d <= std::min(max, kMaxD) && found < 0; ++d) {
		trace.push_back(v);
		for (int k = -d; k <= d; k += 2) {
			int x;
			if (k == -d || (k != d && v[static_cast<size_t>(offset + k - 1)] < v[static_cast<size_t>(offset + k + 1)])) x = v[static_cast<size_t>(offset + k + 1)];
			else x = v[static_cast<size_t>(offset + k - 1)] + 1;
			int y = x - k;
			while (x < n && y < m && equal(x, y)) {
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
	if (found < 0) {
		hunks.push_back({ { prefix, prefix + n }, { prefix, prefix + m } });
		return hunks;
	}
	// back through the trace (Coglan's walk): the kept (diagonal) lines, from the end
	std::vector<std::pair<int, int>> kept;
	int x = n, y = m;
	for (int d = found; d >= 0; --d) {
		const std::vector<int>& pv = trace[static_cast<size_t>(d)];
		const int k = x - y;
		const int pk = (k == -d || (k != d && pv[static_cast<size_t>(offset + k - 1)] < pv[static_cast<size_t>(offset + k + 1)])) ? k + 1 : k - 1;
		const int px = pv[static_cast<size_t>(offset + pk)];
		const int py = px - pk;
		while (x > px && y > py) {
			kept.push_back({ x - 1, y - 1 });
			--x;
			--y;
		}
		x = px;
		y = py;
	}
	std::reverse(kept.begin(), kept.end());
	// hunks between kept lines
	int ai = 0, bi = 0;
	auto flush = [&](int to_a, int to_b) {
		if (to_a > ai || to_b > bi) hunks.push_back({ { prefix + ai, prefix + to_a }, { prefix + bi, prefix + to_b } });
	};
	for (const auto& [ka, kb] : kept) {
		flush(ka, kb);
		ai = ka + 1;
		bi = kb + 1;
	}
	flush(n, m);
	return hunks;
}

bool merge_words(const std::string& base, const std::string& ours, const std::string& theirs, std::string& out) {
	if (ours == theirs) {
		out = ours;
		return true;
	}
	if (ours == base) {
		out = theirs;
		return true;
	}
	if (theirs == base) {
		out = ours;
		return true;
	}
	// each side's changed span of the base: common prefix and suffix
	auto span = [&](const std::string& side, size_t& from, size_t& to_base, size_t& to_side) {
		size_t p = 0;
		while (p < base.size() && p < side.size() && base[p] == side[p]) ++p;
		size_t s = 0;
		while (s < base.size() - p && s < side.size() - p && base[base.size() - 1 - s] == side[side.size() - 1 - s]) ++s;
		from = p;
		to_base = base.size() - s;
		to_side = side.size() - s;
	};
	size_t of, ob, os, tf, tb, ts;
	span(ours, of, ob, os);
	span(theirs, tf, tb, ts);
	// overlapping (or touching insertions at one point): a real conflict
	if (!(ob < tf || tb < of)) return false;
	if (ob <= tf) out = base.substr(0, of) + ours.substr(of, os - of) + base.substr(ob, tf - ob) + theirs.substr(tf, ts - tf) + base.substr(tb);
	else out = base.substr(0, tf) + theirs.substr(tf, ts - tf) + base.substr(tb, of - tb) + ours.substr(of, os - of) + base.substr(ob);
	return true;
}

void Merge::init(std::string_view base, std::string_view ours, std::string_view theirs) {
	bool fb = true, fo = true, ft = true, cb = false, co = false, ct = false;
	base_ = split_lines(base, &fb, &cb);
	ours_ = split_lines(ours, &fo, &co);
	theirs_ = split_lines(theirs, &ft, &ct);
	final_newline_ = fo || ft || fb;
	crlf_ = co || ct || cb;
	result_ = base_;
	chunks_.clear();
	changes_.clear();
	const std::vector<Hunk> ho = diff_lines(base_, ours_), ht = diff_lines(base_, theirs_);
	// the hunks of both sides lined up on the base; ones that overlap (or touch) make one chunk
	size_t i = 0, j = 0;
	int delta_o = 0, delta_t = 0; // side line - base line, outside the hunks seen so far
	while (i < ho.size() || j < ht.size()) {
		Chunk c;
		bool from_o;
		if (j >= ht.size() || (i < ho.size() && ho[i].b.start <= ht[j].b.start)) from_o = true;
		else from_o = false;
		c.base = from_o ? ho[i].b : ht[j].b;
		std::vector<const Hunk*> in_o, in_t;
		if (from_o) in_o.push_back(&ho[i++]);
		else in_t.push_back(&ht[j++]);
		// grow while a hunk of either side overlaps or touches the chunk's base range
		for (bool grew = true; grew;) {
			grew = false;
			auto touches = [&](const Hunk& h) { return h.b.start <= c.base.end && c.base.start <= h.b.end; };
			while (i < ho.size() && touches(ho[i])) {
				c.base.start = std::min(c.base.start, ho[i].b.start);
				c.base.end = std::max(c.base.end, ho[i].b.end);
				in_o.push_back(&ho[i++]);
				grew = true;
			}
			while (j < ht.size() && touches(ht[j])) {
				c.base.start = std::min(c.base.start, ht[j].b.start);
				c.base.end = std::max(c.base.end, ht[j].b.end);
				in_t.push_back(&ht[j++]);
				grew = true;
			}
		}
		auto side_range = [&](const std::vector<const Hunk*>& in, int& delta) {
			Range r{ c.base.start + delta, c.base.end + delta };
			if (!in.empty()) {
				r.start = in.front()->s.start - (in.front()->b.start - c.base.start);
				const int after = in.back()->s.end - in.back()->b.end;
				r.end = c.base.end + after;
				delta = after;
			}
			return r;
		};
		c.ours = side_range(in_o, delta_o);
		c.theirs = side_range(in_t, delta_t);
		const bool changed_o = !in_o.empty(), changed_t = !in_t.empty();
		c.state = { changed_o ? State::Pending : State::None, changed_t ? State::Pending : State::None };
		if (changed_o && changed_t) {
			c.same = side_lines(c, Side::Ours) == side_lines(c, Side::Theirs);
			c.kind = c.same ? Kind::Modified : Kind::Conflict;
		}
		if (!c.conflict()) {
			const Range& s = changed_o ? c.ours : c.theirs;
			c.kind = c.base.size() == 0 ? Kind::Added : s.size() == 0 ? Kind::Deleted : Kind::Modified;
		}
		c.result = c.base;
		chunks_.push_back(c);
	}
}

std::vector<std::string> Merge::side_lines(const Chunk& c, Side side) const {
	const std::vector<std::string>& src = side == Side::Ours ? ours_ : theirs_;
	const Range& r = side == Side::Ours ? c.ours : c.theirs;
	std::vector<std::string> out;
	for (int k = r.start; k < r.end && k < static_cast<int>(src.size()); ++k) out.push_back(src[static_cast<size_t>(k)]);
	return out;
}

std::string Merge::result_text() const {
	std::string out;
	for (size_t k = 0; k < result_.size(); ++k) {
		out += result_[k];
		if (k + 1 < result_.size() || final_newline_) out += '\n';
	}
	return out;
}

int Merge::unresolved() const {
	return static_cast<int>(std::count_if(chunks_.begin(), chunks_.end(), [](const Chunk& c) { return !c.resolved(); }));
}

int Merge::unresolved_conflicts() const {
	return static_cast<int>(std::count_if(chunks_.begin(), chunks_.end(), [](const Chunk& c) { return c.conflict() && !c.resolved(); }));
}

int Merge::next_unresolved(int from, int dir) const {
	const int n = count();
	for (int step = 1; step <= n; ++step) {
		const int k = ((from + dir * step) % n + n) % n;
		if (!chunks_[static_cast<size_t>(k)].resolved()) return k;
	}
	return -1;
}

int Merge::chunk_at_side(Side side, int line) const {
	for (int k = 0; k < count(); ++k) {
		const Range& r = side == Side::Ours ? chunks_[static_cast<size_t>(k)].ours : chunks_[static_cast<size_t>(k)].theirs;
		if (line >= r.start && (line < r.end || (r.size() == 0 && line == r.start))) return k;
	}
	return -1;
}

int Merge::chunk_at_result(int line) const {
	for (int k = 0; k < count(); ++k) {
		const Range& r = chunks_[static_cast<size_t>(k)].result;
		if (line >= r.start && (line < r.end || (r.size() == 0 && line == r.start))) return k;
	}
	return -1;
}

// result lines [from, from + removed) of chunk `index` become `lines`; the chunks after move
void Merge::replace(int index, int from, int removed, const std::vector<std::string>& lines) {
	result_.erase(result_.begin() + from, result_.begin() + from + removed);
	result_.insert(result_.begin() + from, lines.begin(), lines.end());
	const int delta = static_cast<int>(lines.size()) - removed;
	Chunk& c = chunks_[static_cast<size_t>(index)];
	c.result.end += delta;
	for (size_t k = static_cast<size_t>(index) + 1; k < chunks_.size(); ++k) {
		chunks_[k].result.start += delta;
		chunks_[k].result.end += delta;
	}
	changes_.push_back({ from, removed, lines });
}

bool Merge::apply(int i, Side side) {
	if (i < 0 || i >= count()) return false;
	Chunk& c = chunks_[static_cast<size_t>(i)];
	State& mine = c.state[static_cast<size_t>(side)];
	if (mine != State::Pending) return false;
	State& other = c.state[1 - static_cast<size_t>(side)];
	const std::vector<std::string> lines = side_lines(c, side);
	if (c.conflict() && other == State::Applied) {
		// the other side is there: this one below it (both)
		replace(i, c.result.end, 0, lines);
	} else {
		replace(i, c.result.start, c.result.size(), lines);
	}
	mine = State::Applied;
	// the same change on both sides: one apply takes both
	if (c.same && other == State::Pending) other = State::Applied;
	return true;
}

bool Merge::ignore(int i, Side side) {
	if (i < 0 || i >= count()) return false;
	State& mine = chunks_[static_cast<size_t>(i)].state[static_cast<size_t>(side)];
	if (mine != State::Pending) return false;
	mine = State::Ignored;
	Chunk& c = chunks_[static_cast<size_t>(i)];
	if (c.same) c.state = { State::Ignored, State::Ignored };
	return true;
}

int Merge::apply_non_conflicting(bool all, Side side) {
	int n = 0;
	for (int k = 0; k < count(); ++k) {
		const Chunk& c = chunks_[static_cast<size_t>(k)];
		if (c.conflict() || c.resolved()) continue;
		for (Side s : { Side::Ours, Side::Theirs }) {
			if ((all || s == side) && c.side(s) == State::Pending && apply(k, s)) {
				++n;
				break;
			}
		}
	}
	return n;
}

bool Merge::simple_lines(const Chunk& c, std::vector<std::string>& merged) const {
	if (!c.conflict() || c.resolved() || c.side(Side::Ours) != State::Pending || c.side(Side::Theirs) != State::Pending) return false;
	// line by line, when the three have the same number of lines
	if (c.base.size() != c.ours.size() || c.base.size() != c.theirs.size() || c.base.size() == 0) return false;
	merged.clear();
	for (int l = 0; l < c.base.size(); ++l) {
		std::string line;
		if (!merge_words(base_[static_cast<size_t>(c.base.start + l)], ours_[static_cast<size_t>(c.ours.start + l)],
				theirs_[static_cast<size_t>(c.theirs.start + l)], line))
			return false;
		merged.push_back(std::move(line));
	}
	return true;
}

bool Merge::simple(int i) const {
	if (i < 0 || i >= count()) return false;
	std::vector<std::string> merged;
	return simple_lines(chunks_[static_cast<size_t>(i)], merged);
}

bool Merge::resolve_simple(int i) {
	if (i < 0 || i >= count()) return false;
	Chunk& c = chunks_[static_cast<size_t>(i)];
	std::vector<std::string> merged;
	if (!simple_lines(c, merged)) return false;
	replace(i, c.result.start, c.result.size(), merged);
	c.state = { State::Applied, State::Applied };
	return true;
}

int Merge::resolve_simple() {
	int n = 0;
	for (int k = 0; k < count(); ++k) n += resolve_simple(k) ? 1 : 0;
	return n;
}

void Merge::accept_file(Side side) {
	const std::vector<std::string>& src = side == Side::Ours ? ours_ : theirs_;
	changes_.push_back({ 0, static_cast<int>(result_.size()), src });
	result_ = src;
	for (Chunk& c : chunks_) {
		c.result = side == Side::Ours ? c.ours : c.theirs;
		if (c.state[static_cast<size_t>(side)] == State::Pending) c.state[static_cast<size_t>(side)] = State::Applied;
		State& other = c.state[1 - static_cast<size_t>(side)];
		if (other == State::Pending) other = State::Ignored;
	}
}

void Merge::sync_to(std::string_view text) {
	std::vector<std::string> now = split_lines(text);
	if (now == result_) return;
	const int n = static_cast<int>(result_.size()), m = static_cast<int>(now.size());
	int p = 0;
	while (p < n && p < m && result_[static_cast<size_t>(p)] == now[static_cast<size_t>(p)]) ++p;
	int s = 0;
	while (s < n - p && s < m - p && result_[static_cast<size_t>(n - 1 - s)] == now[static_cast<size_t>(m - 1 - s)]) ++s;
	const int old_end = n - s, delta = m - n;
	for (Chunk& c : chunks_) {
		if (c.result.end < p || (c.result.end == p && c.result.size() > 0)) continue; // before the change
		if (c.result.start > old_end || (c.result.start == old_end && old_end > p)) {
			c.result.start += delta;
			c.result.end += delta;
			continue;
		}
		// the change touches the chunk: it takes the changed lines, and counts as resolved by hand
		const int end = std::max(c.result.end, old_end) + delta;
		c.result.start = std::min(c.result.start, p);
		c.result.end = std::max(c.result.start, end);
		c.edited = true;
	}
	result_ = std::move(now);
}

std::vector<Change> Merge::take_changes() {
	std::vector<Change> out;
	out.swap(changes_);
	return out;
}

} // namespace ed::merge3
