// The model of the 3-way merge window (no UI), the way IntelliJ IDEA merges:
//
// - Three texts: the common ancestor (base, index stage :1), ours (yours, :2) and
//   theirs (:3). Each side is diffed against the base; the changes of both sides
//   are lined up on the base into chunks. A chunk changed by one side only, or by
//   both in the same way, is a plain change (modified / added / deleted); one
//   changed differently by both is a conflict.
// - The result starts as the BASE: no change is in it until it is applied. Each
//   side of each chunk is Pending until applied (its lines go into the result;
//   applying the other side of a conflict afterwards appends it: both) or
//   ignored. A chunk is resolved once a side was applied, both were ignored, or
//   the user edited it by hand.
// - The result's lines of every chunk are tracked through every change, the
//   model's and the user's typing (sync_to: the one changed range of lines).
#pragma once

#include <array>
#include <string>
#include <string_view>
#include <vector>

namespace ed::merge3 {

enum class Side { Ours = 0, Theirs = 1 };
enum class Kind { Modified, Added, Deleted, Conflict };
enum class State { None, Pending, Applied, Ignored }; // None: that side did not change the chunk

struct Range {
	int start = 0, end = 0; // lines [start, end)
	int size() const { return end - start; }
};

struct Chunk {
	Range base, ours, theirs;
	Kind kind = Kind::Modified;
	bool same = false;                         // both sides made the same change
	std::array<State, 2> state{ State::None, State::None };
	Range result;                              // its lines in the result now
	bool edited = false;                       // changed by hand
	bool conflict() const { return kind == Kind::Conflict; }
	bool resolved() const;
	State side(Side s) const { return state[static_cast<size_t>(s)]; }
};

// One change of the result, in lines, for the view to replay in its editor.
struct Change {
	int from = 0, removed = 0;           // lines of the result before the change
	std::vector<std::string> inserted;   // lines put there
};

// The lines of a text ("\r\n" and "\n" both end a line); `final_newline` tells
// whether the last line ended with one.
std::vector<std::string> split_lines(std::string_view text, bool* final_newline = nullptr, bool* crlf = nullptr);

// One of a side's changes against the base: base lines [b.start, b.end) became side lines [s.start, s.end).
struct Hunk {
	Range b, s;
};
std::vector<Hunk> diff_lines(const std::vector<std::string>& base, const std::vector<std::string>& side);

// The 3-way merge of one line where both sides changed different parts of it; false when they overlap.
bool merge_words(const std::string& base, const std::string& ours, const std::string& theirs, std::string& out);

class Merge {
public:
	void init(std::string_view base, std::string_view ours, std::string_view theirs);

	const std::vector<std::string>& lines(Side side) const { return side == Side::Ours ? ours_ : theirs_; }
	const std::vector<std::string>& base() const { return base_; }
	const std::vector<std::string>& result() const { return result_; }
	std::string result_text() const; // joined with "\n" (the file's final newline kept)
	bool final_newline() const { return final_newline_; }
	bool crlf() const { return crlf_; }

	const std::vector<Chunk>& chunks() const { return chunks_; }
	int count() const { return static_cast<int>(chunks_.size()); }
	int unresolved() const;            // chunks left
	int unresolved_conflicts() const;  // conflicts among them
	// next (dir 1) / previous (dir -1) unresolved chunk after `from`, wrapping; -1 when none
	int next_unresolved(int from, int dir) const;
	// the chunk at a line of a pane (ours / theirs) or of the result; -1 when none
	int chunk_at_side(Side side, int line) const;
	int chunk_at_result(int line) const;

	// apply or ignore one side of chunk i; false when that side was already decided (or has no change)
	bool apply(int i, Side side);
	bool ignore(int i, Side side);
	// every plain (non-conflicting) change still pending: of one side, or of both (all = true)
	int apply_non_conflicting(bool all, Side side);
	// conflicts whose sides changed different parts of the same lines, or the same: merged; returns how many
	int resolve_simple();
	// conflict i can be merged so (its magic wand); resolve that one
	bool simple(int i) const;
	bool resolve_simple(int i);
	// the whole file from one side (every chunk resolved)
	void accept_file(Side side);

	// the result changed in the view (typing, undo): its new text
	void sync_to(std::string_view text);
	// the model's changes, in order, for the view
	std::vector<Change> take_changes();

private:
	void replace(int chunk, int from, int removed, const std::vector<std::string>& lines);
	std::vector<std::string> side_lines(const Chunk& c, Side side) const;
	bool simple_lines(const Chunk& c, std::vector<std::string>& merged) const;

	std::vector<std::string> base_, ours_, theirs_, result_;
	std::vector<Chunk> chunks_;
	std::vector<Change> changes_;
	bool final_newline_ = true, crlf_ = false;
};

} // namespace ed::merge3
