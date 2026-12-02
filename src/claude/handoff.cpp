#include "claude/handoff.hpp"

#include <algorithm>
#include <format>

namespace ed::claude {

namespace {

// at most `n` bytes, cut on a character boundary, one line ("…" when cut)
std::string clip(std::string_view text, size_t n, bool one_line = true) {
	std::string s;
	s.reserve(std::min(text.size(), n + 4));
	bool space = false;
	for (char c : text) {
		if (one_line && (c == '\n' || c == '\r' || c == '\t')) c = ' ';
		if (one_line && c == ' ') {
			if (space || s.empty()) continue;
			space = true;
		} else space = false;
		s += c;
	}
	while (!s.empty() && s.back() == ' ') s.pop_back();
	if (s.size() <= n) return s;
	size_t cut = n;
	while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0) == 0x80) --cut;
	s.resize(cut);
	while (!s.empty() && s.back() == ' ') s.pop_back();
	return s + "\xE2\x80\xA6";
}

struct Turn {
	std::string request, answer;
};

} // namespace

std::string handoff_summary(const std::vector<Block>& blocks, const HandoffInfo& info, size_t max_chars) {
	std::vector<Turn> turns;
	std::vector<std::string> edited;
	for (const Block& b : blocks) {
		if (b.kind == Block::Kind::User) {
			const std::string text = without_image_lines(b.text);
			if (text.find_first_not_of(" \n\t") == std::string::npos) continue;
			turns.push_back({ text, {} });
		} else if (b.kind == Block::Kind::Text && b.agent.empty() && !turns.empty()) {
			// the session's own answers (a teammate's report is not one); the last one of a turn wins
			if (b.text.find_first_not_of(" \n\t") != std::string::npos) turns.back().answer = b.text;
		} else if (b.kind == Block::Kind::Tool && !b.tool_arg.empty() &&
				   (b.tool_name == "Edit" || b.tool_name == "Write" || b.tool_name == "MultiEdit" || b.tool_name == "NotebookEdit")) {
			std::erase(edited, b.tool_arg);
			edited.insert(edited.begin(), b.tool_arg);
		}
	}
	const std::vector<std::string>& files = info.files.empty() ? edited : info.files;
	const std::string from = info.from_engine.empty() ? std::string("another engine") : info.from_engine;

	std::string head = std::format("I'm continuing a session I started in {}", from);
	if (!info.cwd.empty()) head += std::format(" in {}", info.cwd);
	if (!info.title.empty()) head += std::format(" (\"{}\")", clip(info.title, 80));
	head += ". Here is where it got to.\n";

	std::string first;
	if (!turns.empty()) first = std::format("\nWhat I asked first:\n> {}\n", clip(turns.front().request, 600));

	std::string files_part;
	if (!files.empty()) {
		files_part = "\nFiles changed so far: ";
		const size_t shown = std::min<size_t>(files.size(), 15);
		for (size_t i = 0; i < shown; ++i) files_part += (i ? ", " : "") + files[i];
		if (files.size() > shown) files_part += std::format(" (and {} more)", files.size() - shown);
		files_part += "\n";
	}

	const std::string tail = std::format(
		"\nRead those files for the current state and go on from where {} stopped; check with me before redoing work that is already done.", from);

	// the latest exchanges, newest kept first when room runs out
	auto exchanges = [&](size_t count) {
		if (count == 0 || turns.empty()) return std::string();
		const size_t start = turns.size() > count ? turns.size() - count : 0;
		// the first request is already above: an only turn has nothing more to say but its answer
		std::string out = "\nLatest exchanges:\n";
		for (size_t i = start; i < turns.size(); ++i) {
			if (i > 0 || turns.size() > 1) out += std::format("- Me: {}\n", clip(turns[i].request, 300));
			if (!turns[i].answer.empty()) out += std::format("- {}: {}\n", from, clip(turns[i].answer, 500));
		}
		return out == "\nLatest exchanges:\n" ? std::string() : out;
	};
	std::string text;
	for (size_t count = 3;; --count) {
		text = head + first + exchanges(count) + files_part + tail;
		if (text.size() <= max_chars || count == 0) break;
	}
	if (text.size() > max_chars) text = clip(text, max_chars > 1 ? max_chars - 3 : 0, false);
	return text;
}

} // namespace ed::claude
