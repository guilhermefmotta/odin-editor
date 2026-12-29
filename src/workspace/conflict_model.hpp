// Two writers (bots, sessions, or a bot and the user) changed the same file: the pure side of the
// Compare modal (workspace/conflict_sheet). Three texts: the base (the ledger's baseline), A (the
// earlier writer's last write, its post-write snapshot) and B (the file now: the later writer's).
// Each side is lined up on the base (git/merge3); every part is a change of one side, of both the
// same way, or a conflict. Per part: take A, take B, take both (A then B), or edit by hand. A part
// one side changed alone starts taken from that side; a conflict starts on B (the file now: nothing
// changes until the user picks).
//
// No files, no UI: unit-tested in tests/unit_conflict.cpp.
#pragma once

#include "git/merge3.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace ed::wsconflict {

enum class Choice { A, B, Both, Edited };

struct Part {
	merge3::Kind kind = merge3::Kind::Modified;
	bool conflict = false;      // both changed it, differently
	bool by_a = false, by_b = false; // which side changed it
	int base_line = 0;          // its first line in the base (0-based)
	std::vector<std::string> base, a, b; // its lines in each text
	Choice choice = Choice::B;
	std::string edited;         // Choice::Edited: its text (lines joined with '\n')
};

struct Compare {
	std::string base, a, b;
	std::vector<Part> parts;
	bool final_newline = true;
	int conflicts() const;
	// the file as the choices make it
	std::string result() const;
	// the result differs from B (the file now): saving it writes something
	bool changes_file() const { return result() != b; }
};

Compare build(std::string_view base, std::string_view a, std::string_view b);

// a choice applied to part `i` (Choice::Edited takes `text`); false when out of range
bool choose(Compare& c, int i, Choice choice, std::string_view text = {});
// every conflict to one choice (A, B or Both)
void choose_all(Compare& c, Choice choice);

// "take A", "take B", "take both", "edited"
std::string_view choice_name(Choice choice);
// what the ledger keeps of a resolution: "A: Maestro, B: Fixo; 2 parts: take A 1, take both 1"
std::string summary(const Compare& c, std::string_view label_a, std::string_view label_b);

// The message that sends the conflict back to a bot to resolve: the file, who wrote what, every
// conflicting part with its three versions, and what to do (merge both intents, keep the file valid).
std::string bot_message(const Compare& c, std::string_view rel, std::string_view label_a, std::string_view label_b);

} // namespace ed::wsconflict
