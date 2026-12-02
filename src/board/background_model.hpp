// What runs in the background, the pure part (no widgets): one row per thing that works without
// being in front (a session's background shell or subagent, a build, a watched pipeline, a Run
// target, a routine run, a session paused by a usage limit), their order, the last line of their
// output, and which of them ended since the last look (to tell the user).
#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace ed::board {

namespace fs = std::filesystem;

struct BgItem {
	enum class Kind : uint8_t { Shell, Agent, Task, Build, Pipeline, Run, Routine, Pause, Cloud };
	// Done / Failed / Stopped: ended a little while ago (kept in view a few minutes, with its exit)
	enum class State : uint8_t { Running, Permission, Stalled, Paused, Done, Failed, Stopped };
	std::string id;          // stable across looks ("<session>:<tool_use_id>", "ci:<dir>:<ref>", "run:<target>")
	std::string group;       // a session's key, else "cloud", "builds", "ci", "run", "routines"
	std::string group_title; // the session's title, "Pipelines", "Run", "Routines"
	std::string project;     // its folder's name
	std::string badge;       // a host ("SSH: box"), an engine other than Claude Code
	Kind kind = Kind::Shell;
	State state = State::Running;
	std::string name;        // the description / command / target / routine
	std::string who, emoji, mascot, color;
	std::string last_line;   // the newest output line / step
	double since = 0.0;      // Activity clock (0 unknown)
	double ended = 0.0;      // Activity clock, when it ended (0: it runs)
	int exit_code = -1;      // a shell's, when it said
	int64_t tokens = -1, tool_uses = -1; // an agent's so far
	int64_t paused_until = 0;
	std::string session_key, tool_use_id, task_id, output_file, target, agent_id;
};

// "⌨" a shell, "✦" an agent... (the row's icon)
const char* kind_icon(BgItem::Kind kind);
const char* kind_word(BgItem::Kind kind);
// the last non-empty line of an output (ANSI codes and carriage-return redraws left out), shortened
std::string last_line(std::string_view output, size_t max = 200);
// the last `max` bytes of a file, from its first whole line ("" when it cannot be read)
std::string file_tail(const fs::path& path, size_t max);
// sessions first (in the order they came), each group's rows by kind then age; needing the user first
void sort_items(std::vector<BgItem>& items);
// it still runs (or waits): not one of the recently ended
bool active(const BgItem& item);
// "exit code 1" / "exited with code 2" in a task's summary: the code, else -1
int exit_code_in(std::string_view text);
// "⚙ 3 running", "" when nothing runs (the recently ended ones are not counted)
std::string status_label(const std::vector<BgItem>& items);

// Which background tasks ended since the last look: a task seen running, now done / failed
// (stopped by the user: not told). The first look tells nothing (what ended before is old news).
class EndWatch {
public:
	struct Seen {
		std::string id, name, who, emoji, group_title, session_key;
		enum class State : uint8_t { Running, Done, Failed, Stopped } state = State::Running;
	};
	struct Ending {
		Seen task;
		bool failed = false;
	};
	std::vector<Ending> update(const std::vector<Seen>& now);

private:
	std::map<std::string, Seen> running_;
	bool primed_ = false;
};

} // namespace ed::board
