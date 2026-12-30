// The bots under each WORKSPACES row, the pure part (docs/plans/multitasking.md B5, B2e): what the
// rows say, built from the activity model's items (src/activity) of one workspace. No widgets here:
// unit-tested (tests/unit_workspace_bots.cpp); the rows themselves are workspace/workspace_bots.
//
//   ▾ ● Workspace 1           wsA · 2 sessions · needs you
//        🦉 Maestro  · Permission A2      ◆ needs you
//        🦉 Maestro  · long job A1        ● working 2m
//        🐙 Fixo     · @fixo fix lint     ● working 40s  ☰ 2
//        +2 idle
//
// One row per item that says something (needs you, error, stuck, working, queued, done unread), in the
// Activity modal's order; the idle open sessions are counted behind "+N idle" (shown on demand).
// A workspace's bots are open by default when it is the one shown or one of them needs the user;
// the user's choice (Entry::bots) wins once made.
#pragma once

#include "activity/activity_model.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace ed::wsbots {

struct Row {
	std::string id;      // the activity item's (act() on it)
	std::string session; // its session's key ("" a queued task)
	std::string bot_id, name, emoji, mascot, color;
	std::string title;   // what it works on: the session's title, else what it does now
	std::string status;  // "◆ needs you", "● working 2m", "✓ done"...
	std::string tone;    // the status' text class: t-amber, t-emerald, t-red, t-cyan, dim
	std::vector<std::string> engines; // of a session on several: small badges beside its work
	std::string tip;     // its tooltip: bot · title · what it does now · engine / model
	activity::State state = activity::State::Idle;
	bool stoppable = false; // its ✕ (hover): a live turn or prompt, a task in a bot's queue
	bool operator==(const Row&) const = default;
};

struct Block {
	std::vector<Row> rows;
	int idle = 0;           // open sessions at rest (idle, finished) not listed ("+N idle")
	bool operator==(const Block&) const = default;
};

// the status words of a state, `since` seconds ago for the ones that last ("● working 2m")
std::string status_of(const activity::Item& item, int64_t now);
const char* tone_of(activity::State state);
// a stop applies to it (ActivityHub::act "stop")
bool stoppable(const activity::Item& item);
Row row_of(const activity::Item& item, int64_t now);

// a workspace's rows from its items (Model::of_workspace: already sorted); the idle and finished ones listed only
// when `show_idle`, else counted
Block block_of(const std::vector<const activity::Item*>& items, int64_t now, bool show_idle);

// the bots folded or open: `stored` the user's choice (-1 none: the default), `current` the
// workspace is the one shown
bool expanded(int stored, bool current, const activity::Counts& counts);

// what makes the rows be built again (rows added, gone, reordered; idle count): the texts alone
// change in place
std::string structure(const Block& block);

// B2e: the item a click on a "needs you" workspace row fronts (its first NeedsYou item with a
// session or a prompt; "" none: the row switches as usual)
std::string waiting_item(const std::vector<const activity::Item*>& items);
// "Go to next needs-you" (Mod+Alt+N): every NeedsYou item, the workspaces in `order` (WORKSPACES'
// order; items of a workspace not in it after), each workspace's in the Activity order
std::vector<std::string> needs_you_order(const activity::Model& model, const std::vector<std::string>& order);
// the one after `current` (an item id or a session key; wraps); the first when `current` is none of them
std::string next_after(const std::vector<std::string>& ids, const activity::Model& model, const std::string& current);

} // namespace ed::wsbots
