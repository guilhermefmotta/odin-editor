// External panels: another program writes a neutral JSON file, the editor draws
// it as a section of the sidebar and runs a configured command for its actions.
// The editor never interprets ids or labels: it only knows the shapes below.
//
// The format (version 1). Required: version, items[].id, items[].label,
// items[].state; everything else is optional and unknown fields are ignored.
//   { "version": 1, "title": "...", "generated_at": "...",
//     "items": [ { "id", "label", "subtitle", "detail", "state", "message",
//                  "actions": [ { "id", "label" } ],
//                  "files": [ { "label", "path", "line", "line_end" } ],
//                  "scope_paths": [ "..." ], "link": { "label", "url" }, "updated_at" } ],
//     "footer": { "label", "entries": [ { "label", "path" } ] } }
// state: attention | error | running | idle | done, shown in that order.
//
// Pure code (no Raven): unit-tested.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace ed::panels {

inline constexpr int kSupportedVersion = 1;

enum class ItemState { Attention, Error, Running, Idle, Done };

struct ItemAction {
	std::string id, label;
};

struct ItemFile {
	std::string label, path;
	int line = 0, line_end = 0; // 1-based; 0 when absent
};

struct Item {
	std::string id, label, subtitle, detail, message, updated_at;
	ItemState state = ItemState::Idle;
	std::vector<ItemAction> actions;
	std::vector<ItemFile> files;
	std::vector<std::string> scope_paths;
	std::string link_label, link_url;
	std::string badge; // LIVE AGENTS: the engine the session runs on ("claude", "codex"...)
	long long pid = 0; // LIVE BOTS: its engine process (another Odin window's session), 0 when unknown
};

struct FooterEntry {
	std::string label, path;
};

struct PanelState {
	enum class Status { Ok, Missing, Invalid };
	Status status = Status::Missing;
	std::string error;   // Invalid: why
	std::string warning; // a newer version, items without the required fields...
	int version = 0;
	std::string title, generated_at;
	std::vector<Item> items; // sorted: attention, error, running, idle, done (stable within a state)
	std::string footer_label;
	std::vector<FooterEntry> footer;

	int attention() const;
};

// "attention" -> Attention...; false for anything else
bool parse_state(std::string_view text, ItemState& state);
const char* state_name(ItemState state);

// the JSON text of a panel file; never throws
PanelState parse_panel(std::string_view text);
// reads and parses the file; Missing when it does not exist (or cannot be read)
PanelState load_panel(const std::string& path);

// ---- actions ----

// the command of a panel + <action id> <item id>, as separate arguments (never a shell line)
std::vector<std::string> action_argv(const std::vector<std::string>& command, const std::string& action_id, const std::string& item_id);

struct ActionOutcome {
	enum class Kind { Done, Conversation, Failed };
	Kind kind = Kind::Failed;
	std::string text; // Done: the last line of stdout; Conversation: stdout; Failed: stderr (or a reason)
};
// exit 0 -> Done, exit 3 -> Conversation (open the Claude session, fill its prompt), else Failed
ActionOutcome classify_action(bool started, int exit_code, const std::string& out, const std::string& err);

// ---- the event log of LIVE AGENTS (claude-events.jsonl) ----

// one line per hook call of the editor's Claude Code plugin, and one per turn of the editor's own
// sessions on any engine: {"session","cwd","event","time","message","engine","source"} (no
// "engine": Claude Code, the plugin's hooks). The panel shows one item per session, its engine as
// its badge. `now` (seconds since the epoch) and `max_age` (seconds): a session whose last event
// is older is over and left out (0: every session; a time that cannot be read: kept).
PanelState claude_events_panel(std::string_view jsonl, size_t max_sessions = 50, long long now = 0, long long max_age = 0);
// "2026-12-10T08:30:00Z" -> seconds since the epoch; -1 when it is not such a time
long long parse_utc(std::string_view text);

} // namespace ed::panels
