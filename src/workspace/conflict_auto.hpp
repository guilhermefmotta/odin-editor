// Two bots changed the same file at the same time: Odin merges it by itself (the pure side of
// workspace/conflict_resolver; the owner's "both fixes are needed, I only do the final review").
//
//  - decide(): the 3-way merge of base (the ledger's baseline) / A (the earlier writer's last write) /
//    B (the file now, the later writer's), git/merge3 per line, then per word inside a line both
//    changed in different places. Three outcomes:
//      AlreadyMerged  the file now already holds A's changes (B edited on top of A's write: its edit
//                     started from A's snapshot, or every A change is in B): nothing to write;
//      Clean          no part truly conflicts: `result` keeps both sides' changes (written by Odin);
//      Conflict       some parts changed differently by both: a resolver bot gets them (prompt()).
//  - prompt(): what the resolver bot is told: both intents (each writer's task, its diff against the
//    base), the conflicting parts with their three versions, that both fixes are needed, where to
//    write. Cross-engine plain text: the editor owns the context, any engine can take it.
//  - verify(): the resolver's result is accepted only with no conflict markers left, not the file it
//    was given unchanged, and every part only one side changed still there as that side wrote it.
//  - attempt_parts(): a failed attempt mapped back onto the Compare's conflicting parts (Compare
//    Writers opens prefilled with it); retry_prompt() / attempts_line() / best_attempt(): the attempts
//    after one was not accepted (told why, another bot the third time), said, the best one kept.
//
// No files, no UI: unit-tested in tests/unit_conflict_auto.cpp.
#pragma once

#include "workspace/conflict_model.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ed::wsauto {

enum class Outcome { AlreadyMerged, Clean, Conflict };

struct Plan {
	Outcome outcome = Outcome::Conflict;
	std::string result;    // Clean: the merged file; AlreadyMerged: the file now
	int from_a = 0, from_b = 0; // parts only A / only B changed (kept)
	int conflicts = 0;     // Conflict: the parts both changed differently
	int words = 0;         // conflicts merged per word (both changed one line in different places)
	std::string why;       // one line: what was decided
	wsconflict::Compare compare; // base / A / B part by part
};

// `b_before`: the file as B's write found it (its tool's originalFile, else the file read when the tool
// started); nullopt when not known
Plan decide(std::string_view base, std::string_view a, std::string_view b, const std::optional<std::string>& b_before = std::nullopt);

// one side for the resolver: who, what it was asked, its text
struct Side {
	std::string name;   // "Fixo"
	std::string intent; // its task / first prompt ("" not known)
	std::string text;   // its version of the file
};
// the lines of `side` that differ from `base`, as a unified-style diff ("@@ base line 3 @@", -/+ lines)
std::string diff_text(std::string_view base, std::string_view side, size_t max_lines = 200);
// the resolver bot's message: `path` the file to write (absolute), `rel` how it is shown
std::string prompt(const Plan& plan, std::string_view path, std::string_view rel, const Side& a, const Side& b);

struct Verdict {
	bool ok = false;
	std::string why; // "conflict markers left", "A's change at line 3 is gone", "unchanged"
};
// the resolver wrote `result` over `given` (the file it was given: B with both sides' non-conflicting changes)
Verdict verify(const Plan& plan, std::string_view given, std::string_view result);
// conflict markers in a text (a line starting with <<<<<<< / >>>>>>> / exactly =======)
bool has_markers(std::string_view text);

// a resolver's `attempt` (written over B) onto the compare: each conflicting part whose lines in the
// attempt can be told becomes Choice::Edited with them; how many did
int attempt_parts(wsconflict::Compare& compare, std::string_view attempt);

// ---- retries (a resolver's attempt not accepted, or out of time) ----

// one resolver attempt that was not accepted
struct Attempt {
	std::string by;   // "Maestro", "Revi on Codex"
	std::string why;  // why it was not accepted ("conflict markers are left in the file", "it took longer than 600 s")
	std::string text; // the file it left ("" none: nothing written, out of time)
	bool operator==(const Attempt&) const = default;
};
// the resolver's message for another attempt after `failed` (oldest first): the first message, then why the
// earlier ones were not accepted; `other_bot`: a different bot / engine takes it over
std::string retry_prompt(std::string_view first, const std::vector<Attempt>& failed, bool other_bot);
// the attempts in one line: "Maestro: conflict markers are left in the file; Maestro again: …"
std::string attempts_line(const std::vector<Attempt>& attempts);
// the failed attempt Compare Writers starts from: the one whose conflicting parts can be told most (ties:
// the latest), -1 when none left a file
int best_attempt(const wsconflict::Compare& compare, const std::vector<Attempt>& attempts);

// "Merged changes from Fixo and Revi in a.c (auto)"
std::string merged_line(std::string_view a, std::string_view b, std::string_view file);

} // namespace ed::wsauto
