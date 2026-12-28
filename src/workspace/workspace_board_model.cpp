#include "workspace/workspace_board_model.hpp"

#include "core/fuzzy.hpp"

#include <algorithm>
#include <cctype>

namespace ed::wsboard {

std::string_view key(Stage s) {
	switch (s) {
	case Stage::Todo: return "todo";
	case Stage::InProgress: return "in-progress";
	case Stage::InReview: return "in-review";
	case Stage::Done: return "done";
	case Stage::Missing: return "missing";
	}
	return "";
}

std::optional<Stage> stage_from_key(std::string_view text) {
	std::string k;
	for (char c : text) {
		const unsigned char u = static_cast<unsigned char>(c);
		if (std::isalnum(u)) k += static_cast<char>(std::tolower(u));
	}
	if (k == "todo") return Stage::Todo;
	if (k == "inprogress" || k == "progress") return Stage::InProgress;
	if (k == "inreview" || k == "review") return Stage::InReview;
	if (k == "done") return Stage::Done;
	return std::nullopt;
}

int column_index(Stage s) {
	switch (s) {
	case Stage::Todo: return 0;
	case Stage::InProgress: return 1;
	case Stage::InReview: return 2;
	case Stage::Done:
	case Stage::Missing: return 3;
	}
	return 0;
}

Stage derived(const wsman::Row& r) {
	wsman::Row present = r;
	present.missing = false;
	return wsman::stage_of(present);
}

bool supersedes(Stage derived, std::optional<Stage> from, Stage chosen) {
	if (derived == chosen) return true;                 // it got there by itself: nothing to keep
	if (from && *from == derived) return false;         // nothing happened since the user chose
	if (derived == Stage::InProgress) return true;      // a bot started: new work always shows
	return column_index(derived) > column_index(chosen); // it moved past the user's column
}

Placement place(Stage auto_column, std::string_view chosen, std::string_view from) {
	Placement p;
	p.column = auto_column;
	if (chosen.empty()) return p;
	const std::optional<Stage> user = stage_from_key(chosen);
	if (!user) {
		p.stale = true; // not a column we know: dropped
		return p;
	}
	if (supersedes(auto_column, stage_from_key(from), *user)) {
		p.stale = true;
		return p;
	}
	p.column = *user;
	p.by_user = true;
	return p;
}

Choice move(Stage auto_column, Stage target) {
	if (target == auto_column || target == Stage::Missing) return {};
	return { std::string(key(target)), std::string(key(auto_column)) };
}

size_t Board::shown() const {
	size_t n = pinned.size();
	for (const auto& c : columns) n += c.size();
	return n;
}

const Card* Board::find(std::string_view id) const {
	for (const Card& c : pinned)
		if (c.row.id == id) return &c;
	for (const auto& col : columns)
		for (const Card& c : col)
			if (c.row.id == id) return &c;
	return nullptr;
}

bool matches(const Card& c, std::string_view query) {
	if (query.empty()) return true;
	std::string hay = c.row.name;
	for (const std::string& root : c.row.roots) hay += "  " + root;
	if (!c.row.branch.empty()) hay += "  " + c.row.branch;
	for (const activity::Item& b : c.bots) {
		if (!b.bot_name.empty()) hay += "  " + b.bot_name;
		if (!b.title.empty()) hay += "  " + b.title;
	}
	return fuzzy::score(query, hay).has_value();
}

Board build(const std::vector<wsman::Row>& rows, const wslist::List& list, const std::map<std::string, std::vector<activity::Item>>& bots,
	std::string_view query, int64_t now_ms, bool show_older) {
	Board board;
	for (const wsman::Row& r : rows) {
		Card c;
		c.row = r;
		c.auto_column = derived(r);
		const wslist::Entry* e = list.find(r.id);
		const Placement p = place(c.auto_column, e ? std::string_view(e->stage) : std::string_view(), e ? std::string_view(e->stage_from) : std::string_view());
		c.column = p.column;
		c.by_user = p.by_user;
		c.stale = p.stale;
		c.pinned = e && e->pinned;
		if (const auto b = bots.find(r.id); b != bots.end()) {
			c.bots = b->second;
			std::stable_sort(c.bots.begin(), c.bots.end(), activity::before);
		}
		if (p.stale) board.stale.push_back(r.id);
		if (!matches(c, query)) continue;
		if (c.pinned) {
			board.pinned.push_back(std::move(c));
			continue;
		}
		if (c.column == Stage::Done && query.empty() && !show_older && (r.used <= 0 || now_ms - r.used > kOlderMs) && !r.active) {
			++board.older;
			continue;
		}
		board.columns[static_cast<size_t>(column_index(c.column))].push_back(std::move(c));
	}
	auto order = [](const Card& a, const Card& b) {
		if (a.row.active != b.row.active) return a.row.active;
		if (a.row.used != b.row.used) return a.row.used > b.row.used;
		if (a.row.name != b.row.name) return a.row.name < b.row.name;
		return a.row.id < b.row.id;
	};
	std::stable_sort(board.pinned.begin(), board.pinned.end(), order);
	for (auto& col : board.columns) std::stable_sort(col.begin(), col.end(), order);
	return board;
}

const char* status_glyph(activity::State s) {
	switch (s) {
	case activity::State::NeedsYou: return "\xE2\x97\x86";   // ◆
	case activity::State::Error:
	case activity::State::Stuck: return "!";
	case activity::State::Working: return "\xE2\x97\x8F";    // ●
	case activity::State::Queued: return "\xE2\x8F\xB8";     // ⏸
	case activity::State::DoneUnread: return "\xE2\x9C\x93"; // ✓
	case activity::State::Idle: return "\xE2\x97\x8B";       // ○
	}
	return "";
}

} // namespace ed::wsboard
