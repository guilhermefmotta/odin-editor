// Skills handed over in words (skill_carry.hpp)
#include "team/skill_carry.hpp"

#include <algorithm>
#include <format>
#include <fstream>
#include <set>
#include <sstream>

namespace ed::team {

namespace {

struct Text {
	std::string description, body;
};

// a SKILL.md's description and body (its frontmatter aside)
bool read_skill_md(const std::filesystem::path& file, Text& out) {
	std::ifstream in(file, std::ios::binary);
	if (!in) return false;
	std::ostringstream ss;
	ss << in.rdbuf();
	std::string text = ss.str();
	std::erase(text, '\r');
	out.body = text;
	if (text.starts_with("---\n")) {
		if (const size_t end = text.find("\n---", 3); end != std::string::npos) {
			const size_t after = text.find('\n', end + 1);
			out.body = after == std::string::npos ? std::string() : text.substr(after + 1);
			std::istringstream front(text.substr(4, end - 4));
			for (std::string line; std::getline(front, line);)
				if (line.starts_with("description:")) out.description = line.substr(12);
		}
	}
	const auto trimmed = [](std::string s) {
		const size_t a = s.find_first_not_of(" \t\n\"'"), b = s.find_last_not_of(" \t\n\"'");
		return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
	};
	out.description = trimmed(out.description);
	while (!out.body.empty() && out.body.front() == '\n') out.body.erase(0, 1);
	while (!out.body.empty() && out.body.back() == '\n') out.body.pop_back();
	return true;
}

// at most `max` bytes, cut at a UTF-8 boundary
std::string cut(const std::string& s, size_t max) {
	if (s.size() <= max) return s;
	size_t at = max;
	while (at > 0 && (static_cast<unsigned char>(s[at]) & 0xC0) == 0x80) --at;
	return s.substr(0, at) + "\xE2\x80\xA6";
}

} // namespace

std::string carried_skills(const std::vector<std::string>& used, const std::vector<engine::SkillSource>& sources, bool list_others, const CarryLimits& limits) {
	const auto source = [&](const std::string& name) -> const engine::SkillSource* {
		const auto it = std::find_if(sources.begin(), sources.end(), [&](const engine::SkillSource& s) { return s.name == name; });
		return it == sources.end() ? nullptr : &*it;
	};
	std::string whole, list;
	std::set<std::string> done;
	size_t total = 0, lines = 0, left = 0;
	const auto line = [&](const engine::SkillSource& s, const std::string& description) {
		if (lines >= limits.listed) {
			++left;
			return;
		}
		++lines;
		list += std::format("- {}{}{} ({})\n", s.name, description.empty() ? "" : ": ", cut(description, 160), (s.dir / "SKILL.md").generic_string());
	};
	for (const std::string& name : used) {
		const engine::SkillSource* s = source(name);
		Text t;
		if (!s || !done.insert(name).second || !read_skill_md(s->dir / "SKILL.md", t)) continue;
		if (total >= limits.total) {
			line(*s, t.description);
			continue;
		}
		const std::string body = cut(t.body, std::min(limits.each, limits.total - total));
		total += body.size();
		whole += std::format("\n### Skill: {}\n{}Its folder: {}{}\n\n{}\n", name, t.description.empty() ? std::string() : t.description + "\n", s->dir.generic_string(),
			body.size() < t.body.size() ? " (cut here: read its SKILL.md for the rest)" : "", body);
	}
	if (list_others) {
		for (const engine::SkillSource& s : sources) {
			Text t;
			if (!done.insert(s.name).second || !read_skill_md(s.dir / "SKILL.md", t)) continue;
			line(s, t.description);
		}
	}
	if (whole.empty() && list.empty()) return {};
	std::string out = "## Your skills\n";
	if (!whole.empty()) out += "Follow a skill when the task fits it.\n" + whole;
	if (!list.empty()) {
		out += whole.empty() ? "When a task fits one of these skills, read its file first and follow it:\n" : "\nMore skills, to read and follow when the task fits:\n";
		out += list;
		if (left > 0) out += std::format("\xE2\x80\xA6" "and {} more.\n", left);
	}
	return out;
}

} // namespace ed::team
