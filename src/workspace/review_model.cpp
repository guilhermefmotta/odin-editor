#include "workspace/review_model.hpp"

#include <algorithm>
#include <cctype>
#include <format>

namespace ed::wsreview {

namespace dm = diffmodel;

namespace {

std::string lower(std::string_view s) {
	std::string out(s);
	for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	return out;
}

std::string base_name(std::string_view path) {
	while (path.size() > 1 && path.back() == '/') path.remove_suffix(1);
	const size_t slash = path.rfind('/');
	return std::string(slash == std::string_view::npos ? path : path.substr(slash + 1));
}

// the lines of a text, '\n' ends each ("a\nb" and "a\nb\n" are both two lines)
std::vector<std::string_view> split_lines(std::string_view text) {
	std::vector<std::string_view> out;
	size_t pos = 0;
	while (pos < text.size()) {
		size_t end = text.find('\n', pos);
		if (end == std::string_view::npos) end = text.size();
		out.push_back(text.substr(pos, end - pos));
		pos = end + 1;
	}
	return out;
}

} // namespace

Place place_of(std::string_view path, const std::vector<std::string>& roots) {
	Place p;
	std::string root;
	for (const std::string& r : roots) {
		if (wslist::path_in(r, path) && r.size() > root.size()) root = r;
	}
	if (root.empty()) {
		p.rel = std::string(path);
		p.service = "Outside the workspace";
		return p;
	}
	p.root = root;
	std::string rel(path.substr(std::min(path.size(), root.size())));
	while (!rel.empty() && rel.front() == '/') rel.erase(0, 1);
	const std::string root_name = base_name(root);
	if (roots.size() > 1) {
		p.service = root_name;
		p.rel = root_name + "/" + rel;
		return p;
	}
	const size_t slash = rel.find('/');
	p.service = slash == std::string::npos ? root_name : rel.substr(0, slash);
	p.rel = rel;
	return p;
}

bool matches(const wsledger::Entry& entry, std::string_view rel, const Filter& filter) {
	using wsledger::Origin;
	switch (filter.who) {
	case Who::All: break;
	case Who::Bots:
		if (entry.origin != Origin::Ai) return false;
		break;
	case Who::Commands:
		if (entry.origin != Origin::Command) return false;
		break;
	case Who::Me:
		if (entry.origin != Origin::Editor && entry.origin != Origin::Claimed) return false;
		break;
	case Who::Session:
		if (entry.session != filter.session) return false;
		break;
	}
	if (filter.text.empty()) return true;
	const std::string hay = lower(rel);
	const std::string needle = lower(filter.text);
	size_t pos = 0;
	while (pos < needle.size()) {
		while (pos < needle.size() && needle[pos] == ' ') ++pos;
		size_t end = needle.find(' ', pos);
		if (end == std::string::npos) end = needle.size();
		if (end > pos && hay.find(needle.substr(pos, end - pos)) == std::string::npos) return false;
		pos = end;
	}
	return true;
}

std::optional<std::string> revert_hunk(std::string_view text, const dm::Diff& diff, int hunk) {
	if (hunk < 0 || hunk >= static_cast<int>(diff.hunks.size())) return std::nullopt;
	const dm::Hunk& h = diff.hunks[static_cast<size_t>(hunk)];
	std::vector<std::string_view> old_side, new_side;
	bool old_no_newline = false, new_no_newline = false;
	dm::LineKind previous = dm::LineKind::Hunk;
	for (int i = h.header + 1; i < static_cast<int>(diff.lines.size()); ++i) {
		const dm::Line& l = diff.lines[static_cast<size_t>(i)];
		if (l.hunk != hunk || l.kind == dm::LineKind::Hunk || l.kind == dm::LineKind::Header) break;
		const std::string_view body = l.text.empty() ? std::string_view() : std::string_view(l.text).substr(1);
		switch (l.kind) {
		case dm::LineKind::Context:
			old_side.push_back(body);
			new_side.push_back(body);
			break;
		case dm::LineKind::Removed: old_side.push_back(body); break;
		case dm::LineKind::Added: new_side.push_back(body); break;
		case dm::LineKind::NoNewline:
			if (previous == dm::LineKind::Removed || previous == dm::LineKind::Context) old_no_newline = true;
			if (previous == dm::LineKind::Added || previous == dm::LineKind::Context) new_no_newline = true;
			break;
		default: break;
		}
		previous = l.kind;
	}
	const std::vector<std::string_view> lines = split_lines(text);
	const bool final_newline = text.empty() || text.back() == '\n';
	// where the hunk's new lines are: "+c,0" means after line c
	const size_t at = new_side.empty() ? static_cast<size_t>(std::max(0, h.new_start)) : static_cast<size_t>(std::max(1, h.new_start) - 1);
	if (at + new_side.size() > lines.size()) return std::nullopt;
	for (size_t k = 0; k < new_side.size(); ++k) {
		if (lines[at + k] != new_side[k]) return std::nullopt;
	}
	// the file's end as the text has it, unless the hunk reaches it (then the old side says)
	const bool to_end = at + new_side.size() == lines.size();
	if (to_end && !new_side.empty() && new_no_newline == final_newline) return std::nullopt; // not the text the diff was made of
	std::vector<std::string_view> out(lines.begin(), lines.begin() + static_cast<std::ptrdiff_t>(at));
	out.insert(out.end(), old_side.begin(), old_side.end());
	out.insert(out.end(), lines.begin() + static_cast<std::ptrdiff_t>(at + new_side.size()), lines.end());
	bool newline = final_newline;
	if (to_end) newline = old_side.empty() ? final_newline : !old_no_newline;
	std::string result;
	for (size_t k = 0; k < out.size(); ++k) {
		result += out[k];
		if (k + 1 < out.size() || newline) result += '\n';
	}
	return result;
}

Comment comment_on(const dm::Diff& diff, int from, int to) {
	Comment c;
	const int n = static_cast<int>(diff.lines.size());
	if (n == 0) return c;
	from = std::clamp(from, 0, n - 1);
	to = std::clamp(to, from, n - 1);
	// a hunk header alone: the whole hunk
	if (from == to && diff.lines[static_cast<size_t>(from)].kind == dm::LineKind::Hunk) {
		const int h = diff.lines[static_cast<size_t>(from)].hunk;
		if (h >= 0) {
			from = diff.hunks[static_cast<size_t>(h)].header + 1;
			to = std::min(n - 1, diff.hunks[static_cast<size_t>(h)].last);
		}
	}
	c.anchor = to;
	for (int i = from; i <= to; ++i) {
		const dm::Line& l = diff.lines[static_cast<size_t>(i)];
		if (l.kind == dm::LineKind::Header || l.kind == dm::LineKind::Hunk || l.kind == dm::LineKind::NoNewline) continue;
		c.lines.push_back(l.text.empty() ? std::string(" ") : l.text);
		if (l.new_no > 0) {
			if (c.from == 0) c.from = l.new_no;
			c.to = l.new_no;
		} else if (l.old_no > 0) {
			if (c.old_from == 0) c.old_from = l.old_no;
			c.old_to = l.old_no;
		}
	}
	return c;
}

std::string where(const Comment& c) {
	if (c.from > 0) return c.to > c.from ? std::format("{}:{}-{}", c.rel, c.from, c.to) : std::format("{}:{}", c.rel, c.from);
	if (c.old_from > 0)
		return c.old_to > c.old_from ? std::format("{} (removed lines {}-{} of the original)", c.rel, c.old_from, c.old_to)
									 : std::format("{} (removed line {} of the original)", c.rel, c.old_from);
	return c.rel;
}

std::string message(const std::vector<Comment>& comments, std::string_view workspace) {
	if (comments.empty()) return {};
	std::string out = comments.size() == 1 ? std::string("I reviewed your changes")
										   : std::format("I reviewed your changes and left {} comments", comments.size());
	if (!workspace.empty()) out += std::format(" (workspace {})", workspace);
	out += comments.size() == 1 ? ". One comment:\n" : ":\n";
	for (size_t i = 0; i < comments.size(); ++i) {
		const Comment& c = comments[i];
		out += std::format("\n{}. {}\n", i + 1, where(c));
		if (!c.lines.empty()) {
			out += "```diff\n";
			for (const std::string& l : c.lines) out += l + "\n";
			out += "```\n";
		}
		out += c.text;
		if (out.back() != '\n') out += '\n';
	}
	out += "\nPlease address these, then tell me what you changed.";
	return out;
}

std::vector<std::pair<std::string, std::vector<Comment>>> by_session(const std::vector<Comment>& comments, const std::string& fallback) {
	std::vector<std::pair<std::string, std::vector<Comment>>> out;
	for (const Comment& c : comments) {
		const std::string& to = c.session.empty() ? fallback : c.session;
		auto it = std::find_if(out.begin(), out.end(), [&](const auto& p) { return p.first == to; });
		if (it == out.end()) {
			out.emplace_back(to, std::vector<Comment>{});
			it = out.end() - 1;
		}
		it->second.push_back(c);
	}
	return out;
}

std::string progress(size_t viewed, size_t total) { return std::format("{}/{} reviewed", viewed, total); }

} // namespace ed::wsreview
