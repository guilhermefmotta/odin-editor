#include "session/fanout.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <unordered_map>
#include <utility>

namespace ed::session {

namespace {

bool blank_char(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

std::string folded(std::string_view text) { // lower case, no spaces: "Kiro CLI" is @kirocli
	std::string out;
	for (const char c : text)
		if (!blank_char(c)) out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	return out;
}

bool name_char(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == '.' || static_cast<unsigned char>(c) >= 0x80; }

} // namespace

bool Fanout::can_pick() const {
	return lanes.size() > 1 && std::any_of(lanes.begin(), lanes.end(), [](const Lane& l) { return l.answer != kNone; });
}

std::vector<Fanout> fanouts_of(const std::vector<Block>& blocks) {
	std::vector<Fanout> out;
	std::unordered_map<std::string, size_t> at;
	auto of = [&](const std::string& id) -> Fanout& {
		const auto [it, fresh] = at.try_emplace(id, out.size());
		if (fresh) {
			out.emplace_back();
			out.back().id = id;
		}
		return out[it->second];
	};
	auto lane_of = [](Fanout& f, const std::string& engine) -> Fanout::Lane& {
		const auto it = std::find_if(f.lanes.begin(), f.lanes.end(), [&](const Fanout::Lane& l) { return l.engine == engine; });
		if (it != f.lanes.end()) return *it;
		f.lanes.emplace_back();
		f.lanes.back().engine = engine;
		return f.lanes.back();
	};
	for (size_t i = 0; i < blocks.size(); ++i) {
		const Block& b = blocks[i];
		if (b.fanout.empty()) continue;
		if (b.kind == Block::Kind::User) {
			Fanout& f = of(b.fanout);
			if (f.ask == Fanout::kNone) f.ask = i;
			for (const std::string& e : b.to) lane_of(f, e);
			continue;
		}
		if (b.kind == Block::Kind::Pick) {
			if (const auto it = at.find(b.fanout); it != at.end()) out[it->second].picked = b.to.empty() ? std::string() : b.to.front(); // the last one counts
			continue;
		}
		if (b.origin.kind != Block::Origin::Kind::Engine) continue;
		Fanout::Lane& l = lane_of(of(b.fanout), b.origin.engine);
		l.blocks.push_back(i);
		if (!b.origin.model.empty()) l.model = b.origin.model;
		if (b.kind == Block::Kind::Text && b.agent.empty() && !b.text.empty()) {
			l.answer = i;
			l.failed = false;
		} else if (b.kind == Block::Kind::Error) {
			l.failed = true;
		}
	}
	return out;
}

EngineMentions engine_mentions(std::string_view text, const std::vector<EngineRef>& engines, const std::vector<BotRef>& bots, const std::vector<std::string>& all) {
	EngineMentions out;
	size_t rest = 0; // past the last engine named
	size_t i = 0;
	while (true) {
		// what may stand between two names: "@codex, @claude and @agy"
		while (i < text.size() && (blank_char(text[i]) || text[i] == ',' || text[i] == '+' || text[i] == '&')) ++i;
		if (!out.engines.empty() && folded(text.substr(i, 3)) == "and" && i + 3 < text.size() && blank_char(text[i + 3])) {
			i += 3;
			continue;
		}
		if (i >= text.size() || text[i] != '@') break;
		size_t end = i + 1;
		while (end < text.size() && name_char(text[end])) ++end;
		// "@codex/readme.md" is a file; "@codex!" a bot started afresh (direct_route)
		if (end < text.size() && !blank_char(text[end]) && text[end] != ',' && text[end] != ':' && text[end] != '+' && text[end] != '&') break;
		const std::string word = folded(text.substr(i + 1, end - i - 1));
		if (word.empty()) break;
		std::vector<std::string> named;
		for (const EngineRef& e : engines)
			if (named.empty() && (folded(e.id) == word || folded(e.name) == word)) named.push_back(e.id);
		if (named.empty() && word == "all") named = all;
		if (match_bot(text.substr(i + 1, end - i - 1), bots) >= 0) {
			if (!named.empty()) out.shadowed = word;
			if (!out.engines.empty()) out.bot = word;
			break;
		}
		if (named.empty()) break;
		for (std::string& e : named)
			if (std::find(out.engines.begin(), out.engines.end(), e) == out.engines.end()) out.engines.push_back(std::move(e));
		i = rest = end;
		if (i < text.size() && text[i] == ':') { // "@codex: ..." the message starts here
			rest = i + 1;
			break;
		}
	}
	while (rest < text.size() && (blank_char(text[rest]) || (!out.engines.empty() && text[rest] == ','))) ++rest;
	out.text = std::string(text.substr(out.engines.empty() ? 0 : rest));
	return out;
}

std::string fanout_refusal(const FanoutAsk& ask) {
	if (!ask.answering.empty())
		return "Refused: your turn answers a message that went to several engines, and a fan-out cannot start another one. Answer it yourself; "
			   "the user can ask the others.";
	if (ask.text.find_first_not_of(" \t\r\n") == std::string::npos) return "session_fanout needs a text: what the other engines are asked.";
	if (!ask.unknown.empty()) {
		std::string names;
		for (const std::string& u : ask.unknown) names += (names.empty() ? "" : ", ") + u;
		return std::format("This session does not run on: {}. session_lanes lists its engines; the user adds others.", names);
	}
	if (ask.targets.empty()) return "Nobody to ask: you are the only engine named, or the only one this session runs on (the user adds others in its header).";
	if (ask.asked >= kMaxAsksPerTurn) return std::format("Refused: you asked the other engines {} times in this turn. End it: their answers come with your next message.", ask.asked);
	return {};
}

} // namespace ed::session
