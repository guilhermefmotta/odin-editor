// The Workspaces table (workspace/workspace_manager), its pure part: a row per workspace and what
// its columns say, the derived state, sorting and filtering, the header's totals, the "ago" times and
// the treemap's layout (squarified: rectangles as close to squares as the sizes allow).
//
// No UI, no files: unit-tested in tests/unit_workspace_manager.cpp.
#pragma once

#include "workspace/workspace_list.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ed::wsman {

// the derived state (the Workspace board's columns, plan B1c), plus a workspace whose folders are gone
enum class Stage { Todo, InProgress, InReview, Done, Missing };

struct Row {
	std::string id, name;
	std::vector<std::string> roots;
	std::string branch;        // of its first folder ("" none / not a repository)
	int64_t used = 0;          // last active (ms; 0 never)
	bool active = false;       // the workspace this window shows
	bool missing = false;      // a folder of it is not on disk
	// its sessions: every record pinned to it, those open now and what they do
	int sessions = 0, open = 0, working = 0, waiting = 0, stuck = 0;
	// its change ledger: entries, those not marked reviewed
	int changes = 0, unreviewed = 0;
	// what it takes on disk: its folders (counted once when shared or nested), its linked worktrees
	// outside them, its sessions' history and transcripts plus its ledger and baselines
	uint64_t folder_bytes = 0, worktree_bytes = 0, session_bytes = 0;
	int worktrees = 0;
	bool sized = false;        // its folders were sized (cached or walked)
	bool sizing = false;       // a walk of one of its folders is under way
};

uint64_t total(const Row& r);
Stage stage_of(const Row& r);
std::string_view stage_label(Stage s); // "Todo", "In progress", "In review", "Done", "Missing"
// "api", "api + 2 folders", "No folder"
std::string repository_line(const Row& r);
// "3", "3 · 1 open"
std::string sessions_line(const Row& r);
// "—", "4", "4 · 2 new"
std::string changes_line(const Row& r);

enum class Sort { Active, Name, Size, Sessions, Changes, Repository, State };
// "active", "name", "size", "sessions", "changes", "repo", "state"
std::optional<Sort> sort_of(std::string_view key);
std::string_view sort_key(Sort s);
std::string_view sort_label(Sort s); // "Last Active", "Name", ...
const std::vector<Sort>& sorts();    // in the dropdown's order
// Last active, size, sessions, changes: biggest / newest first; name, repository, state: A to Z.
// Ties by name, then id (stable whatever came first).
void sort_rows(std::vector<Row>& rows, Sort by);
// every word of `query` (core/fuzzy) in its name, folders or branch ("" matches all)
bool matches(const Row& r, std::string_view query);

// "just now", "5 min ago", "3 h ago", "Yesterday", "4 days ago", "Mar 3" (`then`, `now` in ms; 0: "Never")
std::string ago(int64_t then_ms, int64_t now_ms);

struct Stats {
	uint64_t scanned = 0;   // the workspaces' folders, each counted once
	uint64_t worktrees = 0; // their linked worktrees (inside the folders or not)
	uint64_t sessions = 0;  // history, transcripts, ledgers
	size_t workspaces = 0;
};

// ---- treemap ----
struct Rect {
	float x = 0, y = 0, w = 0, h = 0;
	size_t index = 0; // the weight's index
};
// The rectangles of `weights` (> 0; the others left out) filling (x, y, w, h), each one's area
// proportional to its weight, biggest first, as square as the sizes allow (Bruls, Huizing & van Wijk).
std::vector<Rect> squarify(const std::vector<double>& weights, float x, float y, float w, float h);

} // namespace ed::wsman
