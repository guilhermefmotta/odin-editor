#include "session/direct_route.hpp"

#include "core/fuzzy.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace ed::session {

namespace {

bool blank(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

std::string lower(std::string_view s) {
	std::string out(s);
	for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	return out;
}

// one line, blanks collapsed, at most `n` bytes (cut on a character, "…" when cut)
std::string one_line(std::string_view text, size_t n) {
	std::string out;
	out.reserve(std::min(text.size(), n + 4));
	bool space = false;
	for (char c : text) {
		if (blank(c)) {
			space = !out.empty();
			continue;
		}
		if (space) out += ' ';
		space = false;
		out += c;
	}
	if (out.size() <= n) return out;
	size_t at = n;
	while (at > 0 && (static_cast<unsigned char>(out[at]) & 0xC0) == 0x80) --at;
	out.resize(at);
	while (!out.empty() && out.back() == ' ') out.pop_back();
	return out + "\xE2\x80\xA6";
}

struct Mention {
	size_t from = 0, to = 0; // the '@' and the end of what is kept of it ("!" included)
	size_t next = 0;         // where the word ends (its trailing ':' / ',' too)
	DirectTarget target;
};

// a bot mention starting at `at` ('@'), nullopt when it is not one
std::optional<Mention> mention_at(std::string_view text, size_t at, const std::vector<BotRef>& bots) {
	if (at >= text.size() || text[at] != '@') return std::nullopt;
	size_t end = at + 1;
	while (end < text.size() && !blank(text[end])) ++end;
	std::string_view word = text.substr(at + 1, end - at - 1);
	// "@frontend", "@frontend!", "@frontend:", "@frontend!," (a plugin's "odin:revi" as it is first)
	for (int pass = 0; pass < 2; ++pass) {
		std::string_view w = word;
		if (pass == 1) {
			if (w.empty() || (w.back() != ':' && w.back() != ',')) break;
			w.remove_suffix(1);
		}
		bool fresh = false;
		if (!w.empty() && w.back() == '!') {
			fresh = true;
			w.remove_suffix(1);
		}
		const int i = match_bot(w, bots);
		if (i < 0) continue;
		Mention m;
		m.from = at;
		m.to = at + 1 + w.size() + (fresh ? 1 : 0);
		m.next = end;
		m.target.id = bots[static_cast<size_t>(i)].id;
		m.target.fresh = fresh;
		return m;
	}
	return std::nullopt;
}

size_t skip_blanks(std::string_view text, size_t at) {
	while (at < text.size() && blank(text[at])) ++at;
	return at;
}

// the leading mentions and where the rest starts
std::vector<Mention> leading(std::string_view text, const std::vector<BotRef>& bots, size_t& rest) {
	std::vector<Mention> out;
	size_t at = skip_blanks(text, 0);
	while (at < text.size()) {
		const std::optional<Mention> m = mention_at(text, at, bots);
		if (!m) break;
		out.push_back(*m);
		at = skip_blanks(text, m->next);
	}
	rest = at;
	return out;
}

// the words that join two requests ("@a do X and @b do Y"): trimmed at a task's edges, and a mention after
// one splits the message
bool connector_word(std::string_view word) {
	const std::string w = lower(word);
	return w == "e" || w == "and" || w == "tamb\xC3\xA9m" || w == "too" || w == "&";
}
bool connector_char(char c) { return c == ',' || c == ';' || c == '&' || c == ':'; }
bool word_byte(char c) { return std::isalnum(static_cast<unsigned char>(c)) || (static_cast<unsigned char>(c) & 0x80) != 0 || c == '_'; }

// only blanks and connectors in [from, to)
bool only_connectors(std::string_view text, size_t from, size_t to) {
	size_t at = from;
	while (at < to) {
		if (blank(text[at]) || connector_char(text[at])) {
			++at;
			continue;
		}
		size_t end = at;
		while (end < to && word_byte(text[end])) ++end;
		if (end == at || !connector_word(text.substr(at, end - at))) return false;
		at = end;
	}
	return true;
}

// a mention at `at` splits the message: right after the previous one (only connectors between), at the
// start of a line or a sentence, or after a connector ("e", "and", ",", ";", "&")
bool splits_at(std::string_view text, size_t prev_end, size_t at) {
	if (only_connectors(text, prev_end, at)) return true;
	size_t k = at;
	while (k > 0 && (text[k - 1] == ' ' || text[k - 1] == '\t')) --k;
	if (k == 0 || text[k - 1] == '\n' || text[k - 1] == '\r') return true;
	const char c = text[k - 1];
	if (c == '.' || c == '!' || c == '?' || connector_char(c)) return true;
	size_t w = k;
	while (w > 0 && word_byte(text[w - 1])) --w;
	return w < k && connector_word(text.substr(w, k - w));
}

// every mention that splits a direct message, in order (none: not one)
std::vector<Mention> split_points(std::string_view text, const std::vector<BotRef>& bots) {
	size_t rest = 0;
	std::vector<Mention> out = leading(text, bots, rest);
	if (out.empty()) return out;
	for (size_t at = text.find('@', rest); at != std::string_view::npos; at = text.find('@', at + 1)) {
		if (at > 0 && text[at - 1] == '\\') continue; // "\@backend": never a split
		if (at > 0 && !blank(text[at - 1]) && !connector_char(text[at - 1]) && text[at - 1] != '(') continue; // inside a word: an e-mail
		const std::optional<Mention> m = mention_at(text, at, bots);
		if (!m || !splits_at(text, out.back().next, at)) continue;
		out.push_back(*m);
		at = m->next - 1;
	}
	return out;
}

std::string unescape(std::string_view text) {
	std::string out;
	out.reserve(text.size());
	for (size_t i = 0; i < text.size(); ++i) {
		if (text[i] == '\\' && i + 1 < text.size() && text[i + 1] == '@') continue;
		out += text[i];
	}
	return out;
}

} // namespace

std::string trim_connectors(std::string_view text) {
	for (bool changed = true; changed;) {
		changed = false;
		while (!text.empty() && blank(text.front())) text.remove_prefix(1);
		while (!text.empty() && blank(text.back())) text.remove_suffix(1);
		if (text.empty()) break;
		if (connector_char(text.front())) {
			text.remove_prefix(1);
			changed = true;
			continue;
		}
		if (connector_char(text.back())) {
			text.remove_suffix(1);
			changed = true;
			continue;
		}
		size_t end = 0;
		while (end < text.size() && word_byte(text[end])) ++end;
		if (end > 0 && connector_word(text.substr(0, end)) && (end == text.size() || blank(text[end]) || connector_char(text[end]))) {
			text.remove_prefix(end);
			changed = true;
			continue;
		}
		size_t start = text.size();
		while (start > 0 && word_byte(text[start - 1])) --start;
		if (start < text.size() && connector_word(text.substr(start)) && (start == 0 || blank(text[start - 1]) || connector_char(text[start - 1]))) {
			text.remove_suffix(text.size() - start);
			changed = true;
		}
	}
	return std::string(text);
}

int match_bot(std::string_view word, const std::vector<BotRef>& bots) {
	if (word.empty()) return -1;
	const std::string w = lower(word);
	for (size_t i = 0; i < bots.size(); ++i)
		if (!bots[i].id.empty() && lower(bots[i].id) == w) return static_cast<int>(i);
	for (size_t i = 0; i < bots.size(); ++i)
		if (!bots[i].name.empty() && lower(bots[i].name) == w) return static_cast<int>(i);
	return -1;
}

std::optional<DirectMessage> parse_direct(std::string_view text, const std::vector<BotRef>& bots) {
	const std::vector<Mention> points = split_points(text, bots);
	if (points.empty()) return std::nullopt;
	DirectMessage out;
	std::vector<DirectTarget> pending; // mentions with no text of their own yet: they share the next one's
	auto give = [&](const DirectTarget& target, const std::string& task) {
		const auto same = std::find_if(out.bots.begin(), out.bots.end(), [&](const DirectTarget& t) { return t.id == target.id; });
		if (same == out.bots.end()) {
			out.bots.push_back(target);
			out.tasks.push_back(task);
			return;
		}
		same->fresh = same->fresh || target.fresh;
		std::string& t = out.tasks[static_cast<size_t>(same - out.bots.begin())];
		if (!task.empty() && task != t) t += (t.empty() ? "" : "\n\n") + task; // named twice: both of its parts
	};
	for (size_t i = 0; i < points.size(); ++i) {
		pending.push_back(points[i].target);
		const size_t end = i + 1 < points.size() ? points[i + 1].from : text.size();
		const std::string task = unescape(trim_connectors(text.substr(points[i].next, end - points[i].next)));
		if (task.empty() && i + 1 < points.size()) continue;
		for (const DirectTarget& t : pending) give(t, task);
		pending.clear();
	}
	return out;
}

std::vector<std::pair<int, int>> direct_ranges(std::string_view text, const std::vector<BotRef>& bots) {
	std::vector<std::pair<int, int>> out;
	for (const Mention& m : split_points(text, bots)) out.emplace_back(static_cast<int>(m.from), static_cast<int>(m.to));
	return out;
}

bool leading_position(std::string_view text, int at, const std::vector<BotRef>& bots) {
	if (at < 0 || static_cast<size_t>(at) > text.size()) return false;
	size_t rest = 0;
	const std::vector<Mention> found = leading(text, bots, rest);
	if (static_cast<size_t>(at) == rest) return true;
	if (std::any_of(found.begin(), found.end(), [&](const Mention& m) { return m.from == static_cast<size_t>(at); })) return true;
	// a later request of the same message ("@frontend do X and @ba…")
	const std::vector<Mention> before = split_points(text.substr(0, static_cast<size_t>(at)), bots);
	return !before.empty() && (static_cast<size_t>(at) == 0 || text[static_cast<size_t>(at) - 1] != '\\') && splits_at(text, before.back().next, static_cast<size_t>(at));
}

std::string coordination_context(std::string_view original, const DirectMessage& m, const std::string& bot) {
	if (m.bots.size() < 2) return {};
	std::string out = "Coordinated request: the user sent one message to several bots at once; each does only its own part, in parallel.\n";
	out += "The whole message: \"" + one_line(original, 1200) + "\"\n";
	for (size_t i = 0; i < m.bots.size(); ++i) {
		if (m.bots[i].id == bot) continue;
		out += "- @" + m.bots[i].id + " was asked: " + one_line(m.tasks[i], 600) + "\n";
	}
	out += "Where your part meets theirs (an API contract, a shared file, names), keep to what the message implies and say in your report what you assumed.";
	return out;
}

std::string review_agent(const std::vector<std::pair<std::string, std::vector<std::string>>>& stages) {
	for (const auto& [name, agents] : stages) {
		const std::string n = lower(name);
		const bool review = n.find("review") != std::string::npos || n.find("revis") != std::string::npos || n.find("qa") != std::string::npos;
		if (!review) continue;
		for (const std::string& a : agents)
			if (!a.empty()) return a;
	}
	return {};
}

std::vector<size_t> rank_bots(std::string_view query, const std::vector<BotOption>& bots) {
	std::vector<std::pair<int, size_t>> hits;
	for (size_t i = 0; i < bots.size(); ++i) {
		if (query.empty()) {
			hits.emplace_back(0, i);
			continue;
		}
		std::optional<int> best;
		// the id and the name count fully; the role a bit less (a word of it, not who it is)
		for (const auto& [text, weight] : { std::pair<const std::string*, int>{ &bots[i].id, 0 }, { &bots[i].name, 0 }, { &bots[i].role, -8 } }) {
			if (text->empty()) continue;
			if (const std::optional<int> s = fuzzy::score(query, *text)) {
				const int v = *s + weight;
				if (!best || v > *best) best = v;
			}
		}
		if (best) hits.emplace_back(*best, i);
	}
	std::stable_sort(hits.begin(), hits.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
	std::vector<size_t> out;
	out.reserve(hits.size());
	for (const auto& h : hits) out.push_back(h.second);
	return out;
}

std::string direct_note(const std::string& bot, std::string_view task, std::string_view state, std::string_view status, std::string_view report) {
	std::string out = std::format("[Direct to @{}] task: \"{}\"", bot, one_line(task, 200));
	if (state == "running") return out + " \xE2\x86\x92 still running (the user follows it in this chat)";
	std::string outcome = state == "done" ? std::string() : std::string(state);
	if (!status.empty()) outcome = outcome.empty() ? std::string(status) : outcome + " " + std::string(status);
	const std::string summary = one_line(report, 400);
	out += " \xE2\x86\x92 " + (outcome.empty() ? std::string("done") : outcome);
	if (!summary.empty() && summary != state) out += ": " + summary; // "stopped: stopped" says it once
	return out;
}

std::string notes_block(const std::vector<std::string>& notes) {
	if (notes.empty()) return {};
	std::string out = "<odin-context>\nSince your last turn the user sent these straight to bots from this chat (not through you):\n";
	for (const std::string& n : notes) out += "- " + n + "\n";
	return out + "</odin-context>\n\n";
}

} // namespace ed::session
