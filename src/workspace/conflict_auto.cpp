#include "workspace/conflict_auto.hpp"

#include "git/merge3.hpp"

#include <format>

namespace ed::wsauto {

namespace {

std::string join(const std::vector<std::string>& lines) {
	std::string s;
	for (size_t i = 0; i < lines.size(); ++i) s += (i ? "\n" : "") + lines[i];
	return s;
}

// `block` (non-empty) appears in `lines` as consecutive lines
bool contains_block(const std::vector<std::string>& lines, const std::vector<std::string>& block) {
	if (block.empty()) return true;
	if (block.size() > lines.size()) return false;
	for (size_t i = 0; i + block.size() <= lines.size(); ++i) {
		bool all = true;
		for (size_t k = 0; k < block.size() && all; ++k) all = lines[i + k] == block[k];
		if (all) return true;
	}
	return false;
}

std::string fence(const std::vector<std::string>& lines) {
	std::string s = "```\n";
	for (const std::string& l : lines) s += l + "\n";
	return s + "```\n";
}

bool is_marker(std::string_view l) {
	if (!l.empty() && l.back() == '\r') l.remove_suffix(1);
	return l.starts_with("<<<<<<< ") || l == "<<<<<<<" || l.starts_with(">>>>>>> ") || l == ">>>>>>>" || l == "=======";
}

} // namespace

Plan decide(std::string_view base, std::string_view a, std::string_view b, const std::optional<std::string>& b_before) {
	Plan p;
	p.compare = wsconflict::build(base, a, b);
	for (const wsconflict::Part& part : p.compare.parts) {
		if (part.conflict) ++p.conflicts;
		else if (part.by_a && !part.by_b) ++p.from_a;
		else if (part.by_b && !part.by_a) ++p.from_b;
	}
	if (a == b) {
		p.outcome = Outcome::AlreadyMerged;
		p.result = std::string(b);
		p.conflicts = 0;
		p.why = "the file is A's write: nothing to merge";
		return p;
	}
	// B's edit started from A's write: what both changed is B's edit on top of A's (a patch tool cannot
	// drop what it did not see); A's parts B's write left as the base were dropped: they are put back
	if (b_before && *b_before == a) {
		p.result = p.compare.result(); // A-only parts from A, the rest as B has them
		p.conflicts = 0;
		p.outcome = p.result == b ? Outcome::AlreadyMerged : Outcome::Clean;
		p.why = p.outcome == Outcome::AlreadyMerged ? "B edited the file on top of A's write: both changes are in it"
			: std::format("B edited on top of A's write but dropped {} of A's change{}: put back", p.from_a, p.from_a == 1 ? "" : "s");
		return p;
	}
	merge3::Merge m;
	m.init(base, a, b);
	m.apply_non_conflicting(true, merge3::Side::Ours);
	p.words = m.unresolved_conflicts() > 0 ? m.resolve_simple() : 0;
	if (m.unresolved_conflicts() > 0) {
		p.outcome = Outcome::Conflict;
		p.why = std::format("{} part{} changed differently by both", p.conflicts, p.conflicts == 1 ? "" : "s");
		return p;
	}
	p.conflicts = 0;
	p.result = m.result_text();
	if (m.crlf()) {
		std::string crlf;
		for (char c : p.result) {
			if (c == '\n') crlf += '\r';
			crlf += c;
		}
		p.result = std::move(crlf);
	}
	if (p.result == b) {
		p.outcome = Outcome::AlreadyMerged;
		p.why = "the file already holds both bots' changes";
	} else {
		p.outcome = Outcome::Clean;
		p.why = std::format("{} change{} of A's and {} of B's, no part in conflict{}", p.from_a, p.from_a == 1 ? "" : "s", p.from_b,
			p.words ? std::format(" ({} line{} merged word by word)", p.words, p.words == 1 ? "" : "s") : std::string());
	}
	return p;
}

std::string diff_text(std::string_view base, std::string_view side, size_t max_lines) {
	const std::vector<std::string> bl = merge3::split_lines(base), sl = merge3::split_lines(side);
	std::string out;
	size_t n = 0;
	for (const merge3::Hunk& h : merge3::diff_lines(bl, sl)) {
		if (n >= max_lines) {
			out += "\xE2\x80\xA6 (more changes)\n";
			break;
		}
		out += std::format("@@ base line {} @@\n", h.b.start + 1);
		for (int i = h.b.start; i < h.b.end; ++i, ++n) out += "-" + bl[static_cast<size_t>(i)] + "\n";
		for (int i = h.s.start; i < h.s.end; ++i, ++n) out += "+" + sl[static_cast<size_t>(i)] + "\n";
	}
	return out.empty() ? std::string("(no change)\n") : out;
}

std::string prompt(const Plan& plan, std::string_view path, std::string_view rel, const Side& a, const Side& b) {
	std::string s = std::format(
		"[Odin conflict resolver] Two bots changed {} at the same time and some of their edits conflict. BOTH fixes are needed: "
		"merge them so the file does what A meant AND what B meant. Write the merged file in place (File: {}), keep it valid "
		"(it must build / parse), leave no conflict markers, keep every change of A and of B that does not conflict exactly as "
		"they wrote it, and do not change anything else. The file already holds every change of A and of B that does not conflict; "
		"each conflicting part below reads there as B wrote it. Then say in one or two lines how you merged it.\n",
		rel, path);
	auto intent = [](const Side& side) { return side.intent.empty() ? std::string("(its task is not known)") : side.intent; };
	s += std::format("\nA is {}. Its task: {}\nA's changes against the base:\n```diff\n{}```\n", a.name, intent(a), diff_text(plan.compare.base, a.text));
	s += std::format("\nB is {}. Its task: {}\nB's changes against the base (the file is B's write now):\n```diff\n{}```\n", b.name, intent(b),
		diff_text(plan.compare.base, b.text));
	int k = 0;
	for (const wsconflict::Part& p : plan.compare.parts) {
		if (!p.conflict) continue;
		++k;
		s += std::format("\nConflict {} (base line {}):\nbase:\n{}A ({}):\n{}B ({}, the file now):\n{}", k, p.base_line + 1, fence(p.base), a.name,
			fence(p.a), b.name, fence(p.b));
	}
	return s;
}

bool has_markers(std::string_view text) {
	for (const std::string& l : merge3::split_lines(text))
		if (is_marker(l)) return true;
	return false;
}

Verdict verify(const Plan& plan, std::string_view given, std::string_view result) {
	if (result == given) return { false, "the file was not changed" };
	if (has_markers(result)) return { false, "conflict markers are left in the file" };
	const std::vector<std::string> lines = merge3::split_lines(result);
	for (const wsconflict::Part& p : plan.compare.parts) {
		if (p.conflict || (p.by_a && p.by_b)) continue; // the same change of both, or a conflict: the resolver's call
		const std::vector<std::string>& mine = p.by_a ? p.a : p.b;
		if (!contains_block(lines, mine))
			return { false, std::format("{}'s change at base line {} is gone", p.by_a ? "A" : "B", p.base_line + 1) };
	}
	return { true, "both bots' changes are in it, no markers left" };
}

int attempt_parts(wsconflict::Compare& compare, std::string_view attempt) {
	const std::vector<std::string> bl = merge3::split_lines(compare.b), at = merge3::split_lines(attempt);
	const std::vector<merge3::Hunk> hunks = merge3::diff_lines(bl, at);
	// a line position of B in the attempt: where a region of B starts / ends there
	auto map_start = [&](int x) {
		int delta = 0;
		for (const merge3::Hunk& h : hunks) {
			if (h.b.start > x) break;
			if (h.b.end < x || (h.b.end == x && h.b.start < x)) {
				delta = h.s.end - h.b.end;
				continue;
			}
			return h.s.start;
		}
		return x + delta;
	};
	auto map_end = [&](int x) {
		int delta = 0;
		for (const merge3::Hunk& h : hunks) {
			if (h.b.start > x || (h.b.start == x && h.b.end > x)) break;
			if (h.b.end <= x) {
				delta = h.s.end - h.b.end;
				continue;
			}
			return h.s.end;
		}
		return x + delta;
	};
	int n = 0, offset = 0; // B line - base line before the part
	for (size_t i = 0; i < compare.parts.size(); ++i) {
		wsconflict::Part& p = compare.parts[i];
		const int start = p.base_line + offset, end = start + static_cast<int>(p.b.size());
		offset += static_cast<int>(p.b.size()) - static_cast<int>(p.base.size());
		if (!p.conflict) continue;
		const int s = map_start(start), e = map_end(end);
		if (s < 0 || e < s || e > static_cast<int>(at.size())) continue;
		std::vector<std::string> mine(at.begin() + s, at.begin() + e);
		if (mine == p.b) continue; // left as B: nothing to prefill
		const std::string text = join(mine);
		if (has_markers(text)) continue;
		wsconflict::choose(compare, static_cast<int>(i), wsconflict::Choice::Edited, text);
		++n;
	}
	return n;
}

std::string retry_prompt(std::string_view first, const std::vector<Attempt>& failed, bool other_bot) {
	std::string s(first);
	if (failed.empty()) return s;
	if (other_bot) {
		s += "\nAnother bot's attempts were not accepted:\n";
		for (const Attempt& a : failed) s += std::format("- {}: {}\n", a.by, a.why);
		s += "The file was put back as it was given. Merge it yourself, avoiding what made those attempts fail.\n";
	} else {
		s += std::format("\nYour previous attempt was not accepted: {}. The file was put back as it was given: merge it again and fix that.\n",
			failed.back().why);
	}
	return s;
}

std::string attempts_line(const std::vector<Attempt>& attempts) {
	std::string s;
	for (size_t i = 0; i < attempts.size(); ++i) {
		const bool again = i > 0 && attempts[i].by == attempts[i - 1].by;
		s += std::format("{}{}{}: {}", i ? "; " : "", attempts[i].by, again ? " again" : "", attempts[i].why);
	}
	return s;
}

int best_attempt(const wsconflict::Compare& compare, const std::vector<Attempt>& attempts) {
	int best = -1, score = -1;
	for (size_t i = 0; i < attempts.size(); ++i) {
		if (attempts[i].text.empty()) continue;
		wsconflict::Compare c = compare;
		const int n = has_markers(attempts[i].text) ? 0 : attempt_parts(c, attempts[i].text);
		if (n >= score) {
			score = n;
			best = static_cast<int>(i);
		}
	}
	return best;
}

std::string merged_line(std::string_view a, std::string_view b, std::string_view file) {
	return std::format("Merged changes from {} and {} in {} (auto)", a, b, file);
}

} // namespace ed::wsauto
