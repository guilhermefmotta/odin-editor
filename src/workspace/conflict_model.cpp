#include "workspace/conflict_model.hpp"

#include <format>

namespace ed::wsconflict {

namespace {

std::vector<std::string> slice(const std::vector<std::string>& lines, merge3::Range r) {
	std::vector<std::string> out;
	for (int i = r.start; i < r.end && i < static_cast<int>(lines.size()); ++i) out.push_back(lines[static_cast<size_t>(i)]);
	return out;
}

void append(std::vector<std::string>& out, const std::vector<std::string>& lines) { out.insert(out.end(), lines.begin(), lines.end()); }

std::string join(const std::vector<std::string>& lines, bool final_newline) {
	std::string s;
	for (size_t i = 0; i < lines.size(); ++i) {
		s += lines[i];
		if (i + 1 < lines.size() || final_newline) s += '\n';
	}
	return s;
}

} // namespace

int Compare::conflicts() const {
	int n = 0;
	for (const Part& p : parts) n += p.conflict ? 1 : 0;
	return n;
}

Compare build(std::string_view base, std::string_view a, std::string_view b) {
	Compare c;
	c.base = std::string(base);
	c.a = std::string(a);
	c.b = std::string(b);
	merge3::Merge m;
	m.init(base, a, b);
	bool fb = true;
	merge3::split_lines(b, &fb);
	c.final_newline = b.empty() ? true : fb;
	for (const merge3::Chunk& ch : m.chunks()) {
		Part p;
		p.kind = ch.kind;
		p.conflict = ch.conflict();
		p.by_a = ch.side(merge3::Side::Ours) != merge3::State::None;
		p.by_b = ch.side(merge3::Side::Theirs) != merge3::State::None;
		p.base_line = ch.base.start;
		p.base = slice(m.base(), ch.base);
		p.a = slice(m.lines(merge3::Side::Ours), ch.ours);
		p.b = slice(m.lines(merge3::Side::Theirs), ch.theirs);
		// one side alone: that side's; a conflict or the same change: the file now
		p.choice = p.by_a && !p.by_b ? Choice::A : Choice::B;
		c.parts.push_back(std::move(p));
	}
	return c;
}

std::string Compare::result() const {
	std::vector<std::string> base_lines = merge3::split_lines(base);
	std::vector<std::string> out;
	int at = 0; // next base line
	for (const Part& p : parts) {
		for (; at < p.base_line && at < static_cast<int>(base_lines.size()); ++at) out.push_back(base_lines[static_cast<size_t>(at)]);
		switch (p.choice) {
		case Choice::A: append(out, p.a); break;
		case Choice::B: append(out, p.b); break;
		case Choice::Both:
			append(out, p.a);
			if (p.a != p.b) append(out, p.b);
			break;
		case Choice::Edited:
			if (!p.edited.empty()) append(out, merge3::split_lines(p.edited));
			break;
		}
		at = p.base_line + static_cast<int>(p.base.size());
	}
	for (; at < static_cast<int>(base_lines.size()); ++at) out.push_back(base_lines[static_cast<size_t>(at)]);
	if (out.empty()) return {};
	return join(out, final_newline);
}

bool choose(Compare& c, int i, Choice choice, std::string_view text) {
	if (i < 0 || i >= static_cast<int>(c.parts.size())) return false;
	Part& p = c.parts[static_cast<size_t>(i)];
	p.choice = choice;
	p.edited = choice == Choice::Edited ? std::string(text) : std::string();
	return true;
}

void choose_all(Compare& c, Choice choice) {
	for (int i = 0; i < static_cast<int>(c.parts.size()); ++i)
		if (c.parts[static_cast<size_t>(i)].conflict) choose(c, i, choice);
}

std::string_view choice_name(Choice choice) {
	switch (choice) {
	case Choice::A: return "take A";
	case Choice::B: return "take B";
	case Choice::Both: return "take both";
	case Choice::Edited: return "edited";
	}
	return "";
}

std::string summary(const Compare& c, std::string_view label_a, std::string_view label_b) {
	int n[4] = { 0, 0, 0, 0 };
	int conflicts = 0;
	for (const Part& p : c.parts) {
		if (!p.conflict) continue;
		++conflicts;
		++n[static_cast<int>(p.choice)];
	}
	std::string s = std::format("A: {}, B: {}; {} conflicting part{}", label_a, label_b, conflicts, conflicts == 1 ? "" : "s");
	const char* sep = ": ";
	for (int k = 0; k < 4; ++k) {
		if (!n[k]) continue;
		s += std::format("{}{} {}", sep, choice_name(static_cast<Choice>(k)), n[k]);
		sep = ", ";
	}
	return s;
}

std::string bot_message(const Compare& c, std::string_view rel, std::string_view label_a, std::string_view label_b) {
	std::string s = std::format(
		"Two bots changed {} at the same time and their edits conflict. A is {}'s last write, B is {}'s (the file now). "
		"Resolve it in the file: keep what both meant where you can, keep the file valid, and say what you chose.\n",
		rel, label_a, label_b);
	int k = 0;
	for (const Part& p : c.parts) {
		if (!p.conflict) continue;
		++k;
		s += std::format("\nConflict {} (line {} of the base):\n", k, p.base_line + 1);
		auto block = [&](std::string_view name, const std::vector<std::string>& lines) {
			s += std::format("{}:\n```\n", name);
			for (const std::string& l : lines) s += l + "\n";
			s += "```\n";
		};
		block("base", p.base);
		block(std::format("A ({})", label_a), p.a);
		block(std::format("B ({})", label_b), p.b);
	}
	if (k == 0) s += "\nNo part conflicts any more; check the file reads right.\n";
	return s;
}

} // namespace ed::wsconflict
