#include "session/fork.hpp"

#include <algorithm>
#include <cctype>
#include <format>

namespace ed::session {

namespace {

// at most `n` bytes on a character boundary ("…" when cut); `one_line`: whitespace runs as one space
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
	while (!s.empty() && (s.back() == ' ' || s.back() == '\n')) s.pop_back();
	if (s.size() <= n) return s;
	size_t cut = n;
	while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0) == 0x80) --cut;
	s.resize(cut);
	while (!s.empty() && s.back() == ' ') s.pop_back();
	return s + "\xE2\x80\xA6";
}

bool blank(std::string_view text) { return text.find_first_not_of(" \t\r\n") == std::string_view::npos; }

std::string file_name(std::string_view path) {
	const size_t slash = path.find_last_of("/\\");
	return std::string(slash == std::string_view::npos ? path : path.substr(slash + 1));
}

struct Turn {
	std::string request, answer;
};

} // namespace

std::string_view busy_send_name(BusySend b) {
	switch (b) {
	case BusySend::Parallel: return "parallel";
	case BusySend::Steer: return "steer";
	case BusySend::Queue: return "queue";
	case BusySend::Interrupt: return "interrupt";
	}
	return "parallel";
}

std::optional<BusySend> parse_busy_send(std::string_view text) {
	std::string t;
	for (char c : text)
		if (c != ' ' && c != '"') t += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	if (t == "parallel" || t == "fork") return BusySend::Parallel;
	if (t == "steer") return BusySend::Steer;
	if (t == "queue") return BusySend::Queue;
	if (t == "interrupt") return BusySend::Interrupt;
	return std::nullopt;
}

std::string_view busy_send_label(BusySend b) {
	switch (b) {
	case BusySend::Parallel: return "Run in parallel";
	case BusySend::Steer: return "Steer";
	case BusySend::Queue: return "Queue";
	case BusySend::Interrupt: return "Interrupt & Send";
	}
	return "Run in parallel";
}

BusyChoice busy_choice(BusySend asked, bool chosen, bool waiting, bool can_steer, std::string_view engine_name) {
	BusyChoice out;
	out.action = asked;
	if (asked == BusySend::Steer && !can_steer) {
		const std::string who = engine_name.empty() ? std::string("This engine") : std::string(engine_name);
		// Enter with steer as the setting: the next best thing for one chat, its queue
		if (!chosen) out.action = BusySend::Queue;
		else out.blocked = who + " can't take a message mid-turn: Run in parallel or Queue it.";
		return out;
	}
	// Enter while it waits for the user: a fork would only multiply the waiting
	if (asked == BusySend::Parallel && waiting && !chosen) out.blocked = "Answer the pending permission first, or Run in parallel from the \xE2\x96\xBE menu.";
	return out;
}

std::vector<std::string> text_links(std::string_view text, size_t max) {
	std::vector<std::string> out;
	for (size_t at = 0; out.size() < max;) {
		const size_t a = text.find("http://", at), b = text.find("https://", at);
		const size_t start = std::min(a, b);
		if (start == std::string_view::npos) break;
		size_t end = start;
		while (end < text.size()) {
			const unsigned char c = static_cast<unsigned char>(text[end]);
			if (c <= ' ' || c == '"' || c == '<' || c == '>' || c == '`' || c == ')' || c == ']' || c == '*') break;
			++end;
		}
		std::string link(text.substr(start, end - start));
		while (!link.empty() && (link.back() == '.' || link.back() == ',' || link.back() == ';' || link.back() == ':')) link.pop_back();
		if (link.size() > 10 && std::find(out.begin(), out.end(), link) == out.end()) out.push_back(link);
		at = end;
	}
	return out;
}

namespace {

// `answer` clipped to `n`, then the links the clip cut off
std::string with_links(std::string_view answer, size_t n) {
	std::string out = clip(answer, n);
	std::string extra;
	for (const std::string& link : text_links(answer))
		if (out.find(link) == std::string::npos) extra += (extra.empty() ? "" : " ") + link;
	if (!extra.empty()) out += " Links: " + extra;
	return out;
}

} // namespace

std::string fork_title(std::string_view message) {
	std::string head = clip(message, 60);
	if (head.empty()) head = "parallel run";
	return "\xE2\x86\xB3 " + head;
}

std::string fork_context(const std::vector<Block>& blocks, const ForkInfo& info, size_t max_chars) {
	std::vector<Turn> turns;
	std::vector<std::string> edited;
	for (const Block& b : blocks) {
		if (b.kind == Block::Kind::User) {
			// a message that went to bots, or to an earlier fork: not this chat's own conversation
			if (!b.agent.empty() && b.agent != kSteerMark) continue;
			const std::string text = without_image_lines(b.text);
			if (blank(text)) continue;
			if (b.agent == kSteerMark && !turns.empty()) {
				turns.back().request += "\n(also, sent while it worked) " + text;
				continue;
			}
			turns.push_back({ text, {} });
		} else if (b.kind == Block::Kind::Text && b.agent.empty() && !turns.empty()) {
			if (!blank(b.text)) turns.back().answer = b.text;
		} else if (b.kind == Block::Kind::Tool && !b.tool_arg.empty() &&
				   (b.tool_name == "Edit" || b.tool_name == "Write" || b.tool_name == "MultiEdit" || b.tool_name == "NotebookEdit")) {
			std::erase(edited, b.tool_arg);
			edited.insert(edited.begin(), b.tool_arg);
		}
	}
	const std::string bot = info.bot.empty() ? std::string("the bot") : info.bot;
	std::string head = std::format("You are a parallel run forked from the user's chat with {}", bot);
	if (!info.engine.empty()) head += " on " + info.engine;
	if (!info.title.empty()) head += std::format(" (\"{}\")", clip(info.title, 80));
	head += ". That chat is still at work; the user sent the task above to you so it runs NOW, beside it. "
			"Do only that task: do not redo, undo or finish the chat's own work.\n";
	if (!turns.empty() && turns.back().answer.empty()) head += std::format("\nWhat the chat is doing now:\n> {}\n", clip(turns.back().request, 400));
	std::string editing;
	if (!info.editing.empty()) {
		editing = "\nFiles the chat is editing right now (leave them alone unless the task needs them; an edit of one may wait until the chat is done with it): ";
		const size_t shown = std::min<size_t>(info.editing.size(), 15);
		for (size_t i = 0; i < shown; ++i) editing += (i ? ", " : "") + info.editing[i];
		if (info.editing.size() > shown) editing += std::format(" (and {} more)", info.editing.size() - shown);
		editing += "\n";
	}
	std::string files;
	if (!edited.empty()) {
		files = "\nFiles the chat changed so far: ";
		const size_t shown = std::min<size_t>(edited.size(), 15);
		for (size_t i = 0; i < shown; ++i) files += (i ? ", " : "") + edited[i];
		if (edited.size() > shown) files += std::format(" (and {} more)", edited.size() - shown);
		files += "\n";
	}
	// the chat's other parallel runs: what they were asked and, ended, what they answered (newest kept)
	auto siblings = [&](size_t count, size_t answer_chars) {
		if (count == 0 || info.siblings.empty()) return std::string();
		const size_t start = info.siblings.size() > count ? info.siblings.size() - count : 0;
		std::string out = "\nThe chat's other parallel runs (its own conversation, as much as the chat's: what they found is known to you):\n";
		for (size_t i = start; i < info.siblings.size(); ++i) {
			const ForkInfo::Sibling& s = info.siblings[i];
			out += std::format("- Asked: {} ({})\n", clip(s.task, 200), s.state.empty() ? std::string("running") : s.state);
			if (!blank(s.answer)) out += std::format("  Answered: {}\n", with_links(s.answer, answer_chars));
		}
		return out;
	};
	std::string first;
	if (turns.size() > 1) first = std::format("\nThe chat's first request:\n> {}\n", clip(turns.front().request, 500));
	auto exchanges = [&](size_t count) {
		if (count == 0 || turns.empty()) return std::string();
		const size_t start = turns.size() > count ? turns.size() - count : 0;
		std::string out = "\nThe chat's latest exchanges:\n";
		for (size_t i = start; i < turns.size(); ++i) {
			out += std::format("- User: {}\n", clip(turns[i].request, 300));
			if (!turns[i].answer.empty()) out += std::format("- {}: {}\n", bot, clip(turns[i].answer, 500));
		}
		return out;
	};
	std::string text;
	// room runs out: older exchanges go first, then the older runs, then the runs' answers shrink
	const size_t sibling_counts[] = { 6, 6, 4, 2, 1 }, answer_sizes[] = { 900, 500, 400, 300, 200 };
	for (size_t level = 0; level < 5; ++level) {
		for (size_t count = 4;; --count) {
			text = head + editing + first + exchanges(count) + siblings(sibling_counts[level], answer_sizes[level]) + files;
			if (text.size() <= max_chars || count == (level == 4 ? 0 : 1)) break;
		}
		if (text.size() <= max_chars) break;
	}
	if (text.size() > max_chars) text = clip(text, max_chars > 1 ? max_chars - 3 : 0, false);
	return text;
}

std::string fork_note(std::string_view task, std::string_view state, std::string_view summary, const std::vector<std::string>& files) {
	const std::string what = clip(task, 200);
	if (state == "running")
		return std::format("The user started a parallel run of this chat (a fork, beside you) for: \"{}\". It works on its own; you will hear how it ended.", what);
	std::string out;
	if (state == "done") out = std::format("While you worked, a parallel run of this chat did: \"{}\".", what);
	else if (state == "stopped") out = std::format("A parallel run of this chat for \"{}\" was stopped.", what);
	else out = std::format("A parallel run of this chat for \"{}\" failed.", what);
	if (!files.empty()) {
		out += " Files: ";
		const size_t shown = std::min<size_t>(files.size(), 12);
		for (size_t i = 0; i < shown; ++i) out += (i ? ", " : "") + file_name(files[i]);
		if (files.size() > shown) out += std::format(" (and {} more)", files.size() - shown);
		out += ".";
	}
	if (!blank(summary)) out += " Result: " + with_links(summary, 700);
	return out;
}

std::string fork_sibling_note(std::string_view task, std::string_view state, std::string_view summary, const std::vector<std::string>& files) {
	const std::string what = clip(task, 200);
	std::string out = std::format("Odin: another parallel run of the chat you were forked from (your sibling, asked: \"{}\") ", what);
	if (state == "done") out += "just finished.";
	else if (state == "stopped") out += "was stopped before it finished.";
	else out += "failed.";
	if (!files.empty()) {
		out += " Files it changed: ";
		const size_t shown = std::min<size_t>(files.size(), 12);
		for (size_t i = 0; i < shown; ++i) out += (i ? ", " : "") + file_name(files[i]);
		if (files.size() > shown) out += std::format(" (and {} more)", files.size() - shown);
		out += ".";
	}
	if (!blank(summary)) out += " Its answer: " + with_links(summary, 1500);
	out += " What it found is part of the chat now: use it where your task needs it, do not redo it. Go on with your own task.";
	return out;
}

std::vector<std::string> fork_overlap(std::string_view message, const std::vector<std::string>& editing) {
	std::vector<std::string> out;
	for (const std::string& path : editing) {
		const std::string name = file_name(path);
		if (name.empty()) continue;
		// the file's name as a word of the message (a path that ends with it counts)
		for (size_t at = message.find(name); at != std::string_view::npos; at = message.find(name, at + 1)) {
			const size_t end = at + name.size();
			const bool left = at == 0 || !(std::isalnum(static_cast<unsigned char>(message[at - 1])) || message[at - 1] == '_' || message[at - 1] == '-');
			const bool right = end >= message.size() || !(std::isalnum(static_cast<unsigned char>(message[end])) || message[end] == '_');
			if (left && right) {
				out.push_back(path);
				break;
			}
		}
	}
	return out;
}

std::string fork_quote(std::string_view answer, std::string_view task) {
	std::string out = std::format("> **Parallel run** \xC2\xB7 {}\n>\n", clip(task, 80));
	size_t at = 0;
	while (at <= answer.size()) {
		size_t end = answer.find('\n', at);
		if (end == std::string_view::npos) end = answer.size();
		std::string_view line = answer.substr(at, end - at);
		if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
		out += line.empty() ? std::string(">") : "> " + std::string(line);
		out += "\n";
		at = end + 1;
	}
	while (out.size() > 2 && out.ends_with(">\n") && out[out.size() - 3] == '\n') out.resize(out.size() - 2);
	return out;
}

} // namespace ed::session
