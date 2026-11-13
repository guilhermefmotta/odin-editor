// The model of the three-pane merge resolver (no UI), a port of the Odin
// editor's merge_resolver_model (itself after Git Crab's ThreePaneEditor):
//
// - The result is plain text; every change replaces [from, to) with a text.
// - Each conflict is tracked by POSITION through every change (CodeMirror's
//   mapPos: `from` sticks left, `to` sticks right). Conflicts are never found
//   again by parsing markers, which made Accept land on the wrong conflict.
// - Each side of each conflict is Pending, Applied or Ignored. Accepting the
//   first side replaces the marker block; accepting the other one appends it
//   below (both). Ignoring a side of a block that still has markers removes
//   the block. When an undo brings the markers back, both sides are pending again.
// - The side panes (ours / theirs) are the merged file with only that side's
//   lines in each conflict, so they line up conflict by conflict.
#pragma once

#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace ed::merge {

enum class Side { Ours = 0, Theirs = 1 };
enum class SideState { Pending, Applied, Ignored };
enum class Status { Unresolved, Ours, Theirs, Both, Manual };

struct Conflict {
	std::array<std::string, 2> text;   // that side's lines joined by "\n"
	std::array<int, 2> lines{};        // line count of each side
	std::array<int, 2> start{};        // first line (0-based) in that side's pane
	std::array<std::string, 2> label;  // "HEAD", "feature"
};

struct Block {
	size_t from = 0, to = 0;
};

// One change of the result, for the view to replay in its editor (undoable there).
struct Change {
	size_t from = 0, to = 0;
	std::string insert;
};

bool has_markers(std::string_view text);

class MergeDoc {
public:
	void init(std::string merged);

	const std::string& text() const { return text_; }
	const std::string& side_text(Side side) const { return side_text_[static_cast<size_t>(side)]; }
	int count() const { return static_cast<int>(blocks_.size()); }
	const Conflict& conflict(int i) const { return conflicts_[static_cast<size_t>(i)]; }
	Block block(int i) const { return blocks_[static_cast<size_t>(i)]; }
	SideState side_state(int i, Side side) const { return sides_[static_cast<size_t>(i)][static_cast<size_t>(side)]; }
	std::string_view block_text(int i) const;
	Status status(int i) const;
	int resolved_count() const;
	bool all_resolved() const { return resolved_count() == count(); }
	// next (dir 1) / previous (dir -1) conflict still showing markers after `from`, wrapping; -1 when none
	int next_unresolved(int from, int dir) const;
	// the conflict whose block holds `pos` (or the nearest one after it); -1 when none
	int conflict_at(size_t pos) const;

	// Changes made by this model are queued here for the view, in order.
	std::vector<Change> take_changes();

	// Accept (apply) or ignore one side of conflict i. False when that side was already decided.
	bool handle_side(int i, Side side, bool accept);
	// Accepts one side for every conflict still showing markers; returns how many.
	int accept_all(Side side);

	// The text changed in the view (typing, undo): finds the one changed range
	// (common start and end) and maps the conflicts through it.
	void sync_to(std::string_view new_text);

	// line (0-based) of a byte offset of the result
	int line_of(size_t pos) const;

private:
	void edit(size_t from, size_t to, std::string_view insert);
	// grow: text inserted right at the edge of a block goes inside it (the model
	// appending a side); otherwise outside (the user typing next to a block)
	void apply(size_t from, size_t to, std::string_view insert, bool grow);
	void apply_side(int i, Side side);
	void sync_sides();

	std::string text_;
	std::array<std::string, 2> side_text_;
	std::vector<Conflict> conflicts_;
	std::vector<Block> blocks_;
	std::vector<std::array<SideState, 2>> sides_;
	std::vector<Change> changes_;
};

} // namespace ed::merge
