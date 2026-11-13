#include "git/diff_model.hpp"

#include <algorithm>
#include <charconv>
#include <format>

namespace ed::diffmodel {

namespace {

bool starts_with(std::string_view s, std::string_view prefix) { return s.substr(0, prefix.size()) == prefix; }

// "-12,3" -> 12, 3 (a missing count is 1)
void read_range(std::string_view part, int& start, int& count) {
	start = 0;
	count = 1;
	if (!part.empty() && (part.front() == '-' || part.front() == '+')) part.remove_prefix(1);
	const size_t comma = part.find(',');
	const std::string_view a = part.substr(0, comma);
	std::from_chars(a.data(), a.data() + a.size(), start);
	if (comma != std::string_view::npos) {
		const std::string_view b = part.substr(comma + 1);
		std::from_chars(b.data(), b.data() + b.size(), count);
	}
}

// "@@ -a,b +c,d @@ ..."
bool read_hunk_header(std::string_view line, int& old_start, int& old_count, int& new_start, int& new_count) {
	if (!starts_with(line, "@@ ")) return false;
	const size_t minus = line.find('-', 3);
	const size_t plus = line.find('+', 3);
	if (minus == std::string_view::npos || plus == std::string_view::npos) return false;
	read_range(line.substr(minus, line.find(' ', minus) - minus), old_start, old_count);
	read_range(line.substr(plus, line.find(' ', plus) - plus), new_start, new_count);
	return true;
}

bool continuation(char c) { return (static_cast<unsigned char>(c) & 0xC0) == 0x80; }

} // namespace

Diff parse(std::string_view text) {
	Diff diff;
	int old_left = 0, new_left = 0, old_no = 0, new_no = 0;
	bool in_hunk = false;
	int file = -1;
	size_t pos = 0;
	while (pos < text.size()) {
		size_t end = text.find('\n', pos);
		if (end == std::string_view::npos) end = text.size();
		const std::string_view raw = text.substr(pos, end - pos);
		pos = end + 1;

		Line line;
		line.text = std::string(raw);
		int os = 0, oc = 0, ns = 0, nc = 0;
		if (starts_with(raw, "diff --git ") || (!in_hunk && file < 0 && !starts_with(raw, "@@"))) {
			in_hunk = false;
			diff.file_headers.emplace_back();
			file = static_cast<int>(diff.file_headers.size()) - 1;
			diff.file_headers.back() += line.text + "\n";
		} else if ((!in_hunk || (old_left <= 0 && new_left <= 0)) && read_hunk_header(raw, os, oc, ns, nc)) {
			if (file < 0) {
				diff.file_headers.emplace_back();
				file = 0;
			}
			in_hunk = true;
			old_left = oc;
			new_left = nc;
			old_no = os;
			new_no = ns;
			Hunk hunk;
			hunk.header = static_cast<int>(diff.lines.size());
			hunk.last = hunk.header;
			hunk.old_start = os;
			hunk.new_start = ns;
			hunk.file_header = file;
			diff.hunks.push_back(hunk);
			line.kind = LineKind::Hunk;
			line.hunk = static_cast<int>(diff.hunks.size()) - 1;
		} else if (in_hunk && !raw.empty() && raw.front() == '\\') {
			line.kind = LineKind::NoNewline;
			line.hunk = static_cast<int>(diff.hunks.size()) - 1;
		} else if (in_hunk && (old_left > 0 || new_left > 0)) {
			const char sign = raw.empty() ? ' ' : raw.front();
			line.hunk = static_cast<int>(diff.hunks.size()) - 1;
			if (sign == '+') {
				line.kind = LineKind::Added;
				line.new_no = new_no++;
				--new_left;
				++diff.added;
			} else if (sign == '-') {
				line.kind = LineKind::Removed;
				line.old_no = old_no++;
				--old_left;
				++diff.removed;
			} else {
				line.kind = LineKind::Context;
				line.old_no = old_no++;
				line.new_no = new_no++;
				--old_left;
				--new_left;
			}
		} else {
			// between the files' header lines and the first hunk ("index", "---", "+++", modes)
			in_hunk = false;
			if (file >= 0) diff.file_headers[static_cast<size_t>(file)] += line.text + "\n";
		}
		if (line.hunk >= 0) diff.hunks[static_cast<size_t>(line.hunk)].last = static_cast<int>(diff.lines.size());
		diff.lines.push_back(std::move(line));
	}
	return diff;
}

int hunk_at(const Diff& diff, int line) {
	if (line < 0 || line >= static_cast<int>(diff.lines.size())) return -1;
	if (diff.lines[static_cast<size_t>(line)].hunk >= 0) return diff.lines[static_cast<size_t>(line)].hunk;
	for (size_t h = 0; h < diff.hunks.size(); ++h) {
		if (diff.hunks[h].header > line) return static_cast<int>(h);
	}
	return -1;
}

std::string build_patch(const Diff& diff, int from, int to, bool reverse, bool whole_hunk) {
	if (from > to) std::swap(from, to);
	if (whole_hunk) {
		const int h = hunk_at(diff, from);
		if (h < 0) return {};
		from = diff.hunks[static_cast<size_t>(h)].header;
		to = diff.hunks[static_cast<size_t>(h)].last;
	}
	std::string out;
	int last_file = -1;
	int delta = 0; // lines the hunks before this one add (new - old)
	for (const Hunk& hunk : diff.hunks) {
		if (hunk.last < from || hunk.header > to) continue;
		std::string body;
		int old_count = 0, new_count = 0, changes = 0;
		bool previous_kept = false;
		for (int i = hunk.header + 1; i <= hunk.last; ++i) {
			const Line& l = diff.lines[static_cast<size_t>(i)];
			const bool selected = i >= from && i <= to;
			const std::string_view rest = l.text.empty() ? std::string_view() : std::string_view(l.text).substr(1);
			auto keep = [&](char sign) {
				body += sign;
				body += rest;
				body += '\n';
				previous_kept = true;
			};
			switch (l.kind) {
			case LineKind::Context:
				keep(' ');
				++old_count;
				++new_count;
				break;
			case LineKind::Added:
				if (selected) {
					keep('+');
					++new_count;
					++changes;
				} else if (reverse) {
					keep(' ');
					++old_count;
					++new_count;
				} else {
					previous_kept = false;
				}
				break;
			case LineKind::Removed:
				if (selected) {
					keep('-');
					++old_count;
					++changes;
				} else if (!reverse) {
					keep(' ');
					++old_count;
					++new_count;
				} else {
					previous_kept = false;
				}
				break;
			case LineKind::NoNewline:
				if (previous_kept) body += l.text + "\n";
				break;
			case LineKind::Header:
			case LineKind::Hunk: break;
			}
		}
		if (changes == 0) continue;
		// the side that is applied to stays exact; the other one moves by what earlier hunks changed
		int old_start = hunk.old_start, new_start = hunk.new_start;
		if (!reverse) new_start = std::max(0, old_start + delta + (old_count == 0 ? 1 : 0) - (new_count == 0 ? 1 : 0));
		else old_start = std::max(0, new_start - delta + (new_count == 0 ? 1 : 0) - (old_count == 0 ? 1 : 0));
		if (hunk.file_header != last_file) {
			out += diff.file_headers[static_cast<size_t>(hunk.file_header)];
			last_file = hunk.file_header;
		}
		out += std::format("@@ -{},{} +{},{} @@\n", old_start, old_count, new_start, new_count);
		out += body;
		delta += new_count - old_count;
	}
	return out;
}

bool changed_span(std::string_view a, std::string_view b, int& a_from, int& a_to, int& b_from, int& b_to) {
	if (a == b) return false;
	size_t prefix = 0;
	const size_t shortest = std::min(a.size(), b.size());
	while (prefix < shortest && a[prefix] == b[prefix]) ++prefix;
	while (prefix > 0 && ((prefix < a.size() && continuation(a[prefix])) || (prefix < b.size() && continuation(b[prefix])))) --prefix;
	size_t suffix = 0;
	while (suffix < shortest - prefix && a[a.size() - 1 - suffix] == b[b.size() - 1 - suffix]) ++suffix;
	while (suffix > 0 && ((a.size() - suffix < a.size() && continuation(a[a.size() - suffix])) || (b.size() - suffix < b.size() && continuation(b[b.size() - suffix])))) --suffix;
	if (prefix == 0 && suffix == 0) return false;
	a_from = static_cast<int>(prefix);
	b_from = static_cast<int>(prefix);
	a_to = static_cast<int>(a.size() - suffix);
	b_to = static_cast<int>(b.size() - suffix);
	return true;
}

} // namespace ed::diffmodel
