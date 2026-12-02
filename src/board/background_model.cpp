#include "board/background_model.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <format>
#include <set>

namespace ed::board {

const char* kind_icon(BgItem::Kind k) {
	switch (k) {
	case BgItem::Kind::Shell: return "\xE2\x8C\xA8";        // ⌨
	case BgItem::Kind::Agent: return "\xE2\x9C\xA6";        // ✦
	case BgItem::Kind::Task: return "\xE2\x97\x86";         // ◆
	case BgItem::Kind::Build: return "\xF0\x9F\x94\xA8";    // 🔨
	case BgItem::Kind::Pipeline: return "\xE2\x9F\xB3";     // ⟳
	case BgItem::Kind::Run: return "\xE2\x96\xB6";          // ▶
	case BgItem::Kind::Routine: return "\xE2\x9A\x99";      // ⚙
	case BgItem::Kind::Pause: return "\xE2\x8F\xB8";        // ⏸
	case BgItem::Kind::Cloud: return "\xE2\x98\x81";        // ☁
	}
	return "\xC2\xB7";
}

const char* kind_word(BgItem::Kind k) {
	switch (k) {
	case BgItem::Kind::Shell: return "shell";
	case BgItem::Kind::Agent: return "agent";
	case BgItem::Kind::Task: return "task";
	case BgItem::Kind::Build: return "build";
	case BgItem::Kind::Pipeline: return "pipeline";
	case BgItem::Kind::Run: return "run";
	case BgItem::Kind::Routine: return "routine";
	case BgItem::Kind::Pause: return "usage limit";
	case BgItem::Kind::Cloud: return "cloud session";
	}
	return "";
}

std::string last_line(std::string_view out, size_t max) {
	// from the end: the first line with something visible in it
	size_t end = out.size();
	while (end > 0) {
		const size_t nl = out.rfind('\n', end - 1);
		const size_t start = nl == std::string_view::npos ? 0 : nl + 1;
		std::string_view line = out.substr(start, end - start);
		// a progress bar redraws itself with \r: what is shown is after the last one
		if (const size_t cr = line.find_last_of('\r'); cr != std::string_view::npos && cr + 1 < line.size()) line = line.substr(cr + 1);
		std::string clean;
		for (size_t i = 0; i < line.size(); ++i) {
			const char c = line[i];
			if (c == '\x1b') {
				// CSI ... final byte, OSC ... BEL / ST
				if (i + 1 < line.size() && line[i + 1] == '[') {
					i += 2;
					while (i < line.size() && !(line[i] >= '@' && line[i] <= '~')) ++i;
				} else if (i + 1 < line.size() && line[i + 1] == ']') {
					while (i < line.size() && line[i] != '\a' && !(line[i] == '\x1b' && i + 1 < line.size() && line[i + 1] == '\\')) ++i;
				} else {
					++i;
				}
				continue;
			}
			if (c == '\r') continue;
			clean += c == '\t' ? ' ' : c;
		}
		const size_t a = clean.find_first_not_of(' ');
		if (a != std::string::npos) {
			clean = clean.substr(a, clean.find_last_not_of(' ') - a + 1);
			if (clean.size() > max) {
				size_t n = max;
				while (n > 0 && (static_cast<unsigned char>(clean[n]) & 0xC0) == 0x80) --n;
				clean = clean.substr(0, n) + "\xE2\x80\xA6";
			}
			return clean;
		}
		if (nl == std::string_view::npos) break;
		end = nl;
	}
	return {};
}

std::string file_tail(const fs::path& path, size_t max) {
	std::error_code error;
	const uintmax_t size = fs::file_size(path, error);
	if (error) return {};
	std::ifstream in(path, std::ios::binary);
	if (!in) return {};
	const uintmax_t from = size > max ? size - max : 0;
	in.seekg(static_cast<std::streamoff>(from));
	std::string out(static_cast<size_t>(size - from), '\0');
	in.read(out.data(), static_cast<std::streamsize>(out.size()));
	out.resize(static_cast<size_t>(in.gcount()));
	if (from > 0) {
		if (const size_t nl = out.find('\n'); nl != std::string::npos) out.erase(0, nl + 1);
	}
	return out;
}

void sort_items(std::vector<BgItem>& items) {
	// the groups keep the order of their first row; sessions before the editor's own groups
	std::vector<std::string> order;
	for (const BgItem& i : items) {
		if (std::find(order.begin(), order.end(), i.group) == order.end()) order.push_back(i.group);
	}
	// Claude's sessions first (their background shells and agents), then the cloud, then the rest
	auto tier = [](const std::string& g) {
		return g == "cloud" ? 1 : g == "builds" ? 2 : g == "ci" ? 3 : g == "run" ? 4 : g == "routines" ? 5 : 0;
	};
	std::stable_sort(order.begin(), order.end(), [&](const std::string& a, const std::string& b) { return tier(a) < tier(b); });
	auto rank = [&](const std::string& g) { return static_cast<size_t>(std::find(order.begin(), order.end(), g) - order.begin()); };
	std::stable_sort(items.begin(), items.end(), [&](const BgItem& a, const BgItem& b) {
		if (a.group != b.group) return rank(a.group) < rank(b.group);
		// what needs the user first, what ended last
		auto weight = [](const BgItem& i) { return i.state == BgItem::State::Running ? 1 : active(i) ? 0 : 2; };
		if (weight(a) != weight(b)) return weight(a) < weight(b);
		if (weight(a) == 2) return a.ended > b.ended;
		if (a.kind != b.kind) return static_cast<int>(a.kind) < static_cast<int>(b.kind);
		return a.since > 0 && b.since > 0 ? a.since < b.since : false; // the oldest first
	});
}

bool active(const BgItem& i) { return i.state != BgItem::State::Done && i.state != BgItem::State::Failed && i.state != BgItem::State::Stopped; }

int exit_code_in(std::string_view text) {
	std::string lower(text);
	for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	for (std::string_view key : { std::string_view("exit code"), std::string_view("exited with code"), std::string_view("exit status") }) {
		size_t at = lower.find(key);
		if (at == std::string::npos) continue;
		at += key.size();
		while (at < lower.size() && (lower[at] == ' ' || lower[at] == ':')) ++at;
		size_t end = at;
		while (end < lower.size() && std::isdigit(static_cast<unsigned char>(lower[end]))) ++end;
		if (end > at) return std::atoi(lower.substr(at, end - at).c_str());
	}
	return -1;
}

std::string status_label(const std::vector<BgItem>& items) {
	size_t running = 0, needs = 0;
	for (const BgItem& i : items) {
		running += active(i) ? 1 : 0;
		needs += i.state == BgItem::State::Permission || i.state == BgItem::State::Stalled ? 1 : 0;
	}
	if (running == 0) return {};
	std::string s = std::format("\xE2\x9A\x99 {} running", running);
	if (needs) s += std::format(" \xC2\xB7 {} need{} you", needs, needs == 1 ? "s" : "");
	return s;
}

std::vector<EndWatch::Ending> EndWatch::update(const std::vector<Seen>& now) {
	std::vector<Ending> out;
	std::map<std::string, Seen> running;
	for (const Seen& s : now) {
		if (s.state == Seen::State::Running) {
			running[s.id] = s;
			continue;
		}
		if (!primed_ || !running_.count(s.id)) continue;
		if (s.state == Seen::State::Stopped) continue; // the user stopped it: no news
		out.push_back({ s, s.state == Seen::State::Failed });
	}
	running_ = std::move(running);
	primed_ = true;
	return out;
}

} // namespace ed::board
