// One activity model for everything bots do, the pure part (no widgets, no sessions): docs/plans/
// multitasking.md B0. Every surface that says what runs or what needs the user (the title bar's pill,
// the Activity modal, the status bar, WORKSPACES rows, the Background drawer's count, the Bots
// Board's live cards, the inbox's prompts) reads the same items, so their counts cannot disagree.
//
// An Item is one unit of work across ALL workspaces: a user's session, a delegated bot, a direct
// @bot run, a flow step, a routine run, a task queued for a bot. Its State is exclusive, chosen by
// priority from what its source reports (derive()):
//
//   NeedsYou   a prompt (permission, AskUserQuestion, an MCP elicitation), an MCP ask_user /
//              request_approval, a request deferred while its workspace is not shown, set_status
//              "waiting", a usage limit that does not resume by itself
//   Error      its last turn ended with an error result, or its process died mid-turn
//   Stuck      the stall detectors (session/stuck and the stall notice) say it may be stalled
//   Working    a turn runs
//   Queued     waiting for a slot (the orchestrator's cap, a bot's queue), or a usage limit that
//              resumes by itself at a known time
//   DoneUnread a turn ended while the user was not looking (finished_at > seen_at)
//   Idle       open, nothing to say
//
// Model is the store: items by id, a revision bumped on every real change, per-workspace and
// per-session queries, counts, subscribers. Sources update it incrementally (one item at a time,
// when that source says something changed); nothing here rescans anything.
//
// SeenStore keeps finished_at / seen_at (and whether the turn failed) per session key, so "finished,
// you haven't looked" survives restarts (<config>/activity.json, written by the hub).
//
// API for later milestones (M3 bots under workspaces, M4 forks, M7 the workspace board):
//   model.of_workspace(id)   the items of one workspace, sorted (needs-you first)
//   model.of_session(key)    the item a session is (nullptr: none)
//   model.counts(ws)         the numbers a row / pill shows ("" every workspace)
//   model.subscribe(fn)      told after each batch of changes (unsubscribe with the id it returns)
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ed::activity {

// Conflict: two writers changed one file at the same time (B3c), "conflict:<workspace>:<path>": no session
// of its own (`caller` is the later writer), NeedsYou until resolved in Compare Writers
enum class Kind : uint8_t { Session, Delegation, DirectRun, FlowStep, Routine, QueuedTask, Fork, Conflict };
// in priority order: a lower value wins (and sorts first)
enum class State : uint8_t { NeedsYou, Error, Stuck, Working, Queued, DoneUnread, Idle };
// why it needs the user (State::NeedsYou)
enum class Need : uint8_t { None, Permission, Question, McpAsk, Deferred, Status, Limit, Conflict };

const char* kind_key(Kind kind);   // "session", "delegation", "direct", "flow", "routine", "queued", "parallel", "conflict"
const char* state_key(State state); // "needs-you", "error", "stuck", "working", "queued", "done-unread", "idle"
const char* need_key(Need need);   // "", "permission", "question", "mcp-ask", "deferred", "status", "limit", "conflict"
// the group's caption in the Activity modal: "NEEDS YOU", "ERROR", "STUCK", "WORKING", "QUEUED", "DONE · UNREAD", "IDLE"
const char* state_title(State state);
std::optional<State> state_from(std::string_view key);

// a prompt that waits in a session (its block in the conversation: Allow / Deny answer it there)
struct Prompt {
	size_t block = 0;
	std::string tool, arg, why;
	std::string agent;        // who asks: "" the session's own agent; a subagent's type
	bool question = false;    // AskUserQuestion: answered in its chat
	bool elicitation = false; // an MCP server asks for input
	int64_t when = 0;         // epoch seconds
	bool operator==(const Prompt&) const = default;
};

struct Item {
	std::string id;           // a session's key; "queued:<source>:<id>" for what has no session yet
	Kind kind = Kind::Session;
	State state = State::Idle;
	Need need = Need::None;
	std::string session;      // its session's key ("" a queued task)
	std::string caller;       // the session that started it (a delegation, a direct run, a flow step)
	std::string workspace_id, workspace_name, folder;
	std::string bot_id, bot_name, emoji, mascot, color; // the bot it runs as (its face)
	std::string engine, model; // what actually runs it (the session's own engine id and model)
	std::vector<std::string> engines; // all of a session's engines, by short name, when it runs on several
	std::string title;        // the session's title / the task
	std::string snippet;      // what it does now / asks / said last ("Bash: make test", "paused until 14:05")
	int64_t since = 0;        // epoch seconds: the state's start (the turn's, the prompt's, the queue's)
	int64_t finished_at = 0, seen_at = 0; // the last turn's end, the user's last look (SeenStore)
	bool open = false;        // a live session (a tab, shown or not): WORKSPACES' "N sessions"
	std::vector<Prompt> prompts; // the prompts that wait (the first one is what Allow / Deny answer)
	bool operator==(const Item&) const = default;
};

// what a source knows of one unit of work, turned into its State / Need by derive()
struct Signals {
	bool busy = false;          // a turn runs (Working / Starting)
	size_t prompts = 0;         // prompts that wait
	bool question = false;      // the first prompt is a question
	int asks = 0;               // MCP ask_user / request_approval / deferred requests for it
	bool deferred = false;      // (one of `asks` is a deferred request)
	bool status_waiting = false; // set_status "waiting"
	bool paused = false;        // a usage limit paused it
	bool auto_resume = false;   // ... and it resumes by itself
	bool stuck = false;
	bool failed = false;        // the last turn failed (cleared by a new turn or a look)
	bool queued = false;        // not started: waits for a slot
	bool unread = false;        // finished_at > seen_at
};
State derive(const Signals& s, Need* need = nullptr);

struct Counts {
	int needs_you = 0, error = 0, stuck = 0, working = 0, queued = 0, unread = 0, idle = 0;
	int open = 0; // live sessions among them (any state)
	int total() const { return needs_you + error + stuck + working + queued + unread + idle; }
	bool operator==(const Counts&) const = default;
};

// the order of the Activity modal: by state (needs-you first), then the oldest first among those that
// wait / run (they have waited longest), the newest first among the finished ones, then by title
bool before(const Item& a, const Item& b);

class Model {
public:
	// puts / replaces an item; false when it was already exactly that (nothing changed)
	bool upsert(Item item);
	bool remove(const std::string& id);
	// every item whose id is not in `keep` and whose id starts with `prefix` goes (a source's full list)
	size_t retain(std::string_view prefix, const std::vector<std::string>& keep);
	const Item* find(const std::string& id) const;
	// the item a session is (by its key; a queued task has none)
	const Item* of_session(const std::string& key) const;
	// every item, sorted (before()); `workspace` set: that workspace's only
	std::vector<const Item*> sorted(const std::string& workspace = {}) const;
	std::vector<const Item*> of_workspace(const std::string& workspace) const { return sorted(workspace); }
	// "" every workspace
	Counts counts(const std::string& workspace = {}) const;
	// every workspace's counts in one pass (the WORKSPACES rows)
	std::map<std::string, Counts> counts_by_workspace() const;
	size_t size() const { return items_.size(); }
	uint64_t revision() const { return revision_; }

	// told after changes, once per batch: the hub calls notify() when it has applied one
	int subscribe(std::function<void()> fn);
	void unsubscribe(int id);
	// tells the subscribers when something changed since the last notify(); true when it did
	bool notify();

private:
	std::map<std::string, Item> items_;
	uint64_t revision_ = 0, notified_ = 0;
	int next_listener_ = 0;
	std::vector<std::pair<int, std::function<void()>>> listeners_;
};

// finished_at / seen_at per session key: "done, unread" and "failed" survive restarts
class SeenStore {
public:
	struct Entry {
		int64_t finished_at = 0, seen_at = 0;
		bool failed = false;
		bool operator==(const Entry&) const = default;
	};
	// a turn ended at `when` (failed or not)
	void finished(const std::string& key, int64_t when, bool failed);
	// a new turn started: what it said before is no news any more
	void started(const std::string& key);
	// the user looked at it at `when` (or marked it read)
	void seen(const std::string& key, int64_t when);
	void forget(const std::string& key);
	bool unread(const std::string& key) const;
	bool failed_unread(const std::string& key) const;
	const Entry* find(const std::string& key) const;
	const std::map<std::string, Entry>& entries() const { return entries_; }
	// entries older than `max_age` seconds and read ones go (keeps the file small); how many went
	size_t prune(int64_t now, int64_t max_age);
	std::string to_json() const;
	bool from_json(std::string_view text);
	bool dirty() const { return dirty_; }
	void clean() { dirty_ = false; }

private:
	std::map<std::string, Entry> entries_;
	bool dirty_ = false;
};

// "12s", "4m", "2h", "3d" (the modal's elapsed column)
std::string elapsed(int64_t seconds);
// the pill's text: "◆ 2  ● 3  ✓ 1  ! 1" (needs you, working, done-unread, stuck + error); "" when none
std::string pill_text(const Counts& counts);
// a dump line for tests: "<state> <kind> <bot> · <title> · <workspace> [need] [engine/model]"
std::string describe(const Item& item);

} // namespace ed::activity
