// The Workspace board (workspace/workspace_board; docs/plans/multitasking.md B1c), its pure part:
// which column each workspace's card is in, the user's override and when it goes stale, the Pinned
// strip, the search, the older Done cards hidden behind "Show older".
//
// Columns are the derived state of the Workspaces table (wsman::stage_of: Todo, In progress, In review,
// Done; a workspace whose folder is missing keeps the column its activity says, marked missing).
// The user may drag a card to another column: the entry keeps that column (wslist::Entry::stage) and
// the derived one it had then (stage_from). The derived state wins again, and the override is cleared,
// when it moves on from what it was: a bot starts (In progress always wins), or it reaches / passes the
// user's column (set to Todo, a bot finished with changes to review: In review). So a card the user
// put in Done while a bot finished stays in Done through In review, but one that starts working again
// shows In progress. The user's column is never kept stale.
//
// No UI, no files: unit-tested in tests/unit_workspace_board.cpp.
#pragma once

#include "activity/activity_model.hpp"
#include "workspace/workspace_list.hpp"
#include "workspace/workspace_manager_model.hpp"

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ed::wsboard {

using wsman::Stage;

// the columns, left to right
constexpr std::array<Stage, 4> kColumns = { Stage::Todo, Stage::InProgress, Stage::InReview, Stage::Done };
// a Done card last active longer ago than this is hidden behind "Show older" (unless pinned or searched)
constexpr int64_t kOlderMs = 14LL * 24 * 60 * 60 * 1000;

// "todo", "in-progress", "in-review", "done" (what workspaces.json keeps)
std::string_view key(Stage s);
// a key back; also "progress", "review", "inprogress", "inreview" and the labels ("In progress") for the test hooks
std::optional<Stage> stage_from_key(std::string_view text);
// its position, left to right (0..3)
int column_index(Stage s);

// the derived column of a row: wsman::stage_of, a missing folder aside (the card says it)
Stage derived(const wsman::Row& r);

// where a card goes, given its derived column and the override kept in its entry
struct Placement {
	Stage column = Stage::Todo;
	bool by_user = false; // the user's column ("set by you")
	bool stale = false;   // an override that no longer applies: to be cleared from the entry
};
Placement place(Stage derived, std::string_view chosen, std::string_view from);
// the derived column moved on from `from` past (or onto) the user's `chosen`: the override goes
bool supersedes(Stage derived, std::optional<Stage> from, Stage chosen);

// what the entry keeps after the user drops a card on `target`: "" (and "") when the target is the
// derived column (automatic again), else the target's key and the derived column's
struct Choice {
	std::string stage, from;
	bool operator==(const Choice&) const = default;
};
Choice move(Stage derived, Stage target);

struct Card {
	wsman::Row row;
	Stage column = Stage::Todo;
	Stage auto_column = Stage::Todo; // the derived one
	bool by_user = false, stale = false, pinned = false;
	std::vector<activity::Item> bots; // its activity items, needs-you first (activity::before)
};

struct Board {
	std::vector<Card> pinned;
	std::array<std::vector<Card>, 4> columns; // kColumns' order
	int older = 0;                            // Done cards hidden behind "Show older"
	std::vector<std::string> stale;           // workspaces whose override no longer applies
	size_t shown() const;                     // cards on the board (pinned included)
	const Card* find(std::string_view id) const;
};

// every word of `query` (core/fuzzy, fzf's syntax) in the card's name, folders, branch or its bots'
// names and titles ("" matches all)
bool matches(const Card& c, std::string_view query);

// The board: one card per row (rows: the Workspaces table's facts with the activity counts), placed by
// its entry's override, pinned ones in the strip, filtered by `query`, each column by last active (the
// workspace this window shows first among equals). Done cards older than kOlderMs are counted in
// `older` and left out unless `show_older` or a query.
Board build(const std::vector<wsman::Row>& rows, const wslist::List& list, const std::map<std::string, std::vector<activity::Item>>& bots,
	std::string_view query, int64_t now_ms, bool show_older);

// a bot row's status mark: ✓ done (unread), ● working, ◆ needs you, ! stuck / error, ⏸ paused (queued), ○ idle
const char* status_glyph(activity::State s);

} // namespace ed::wsboard
