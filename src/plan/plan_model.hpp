// Plan Review, the pure part (no widgets, no sessions, no files): what "a plan" is and what can be
// said about it.
//
// A plan is the markdown a planner made: Claude's ExitPlanMode (its input's `plan`), an ACP agent's
// plan entries (session/update "plan", a checklist), or a plan file a session wrote (Write / Edit of
// docs/planos/plano-x.md, plans/x.md, *plan*.md). It comes from ONE session (the planner's: its key,
// its bot, its engine); each new ExitPlanMode / rewrite of the file / plan update is a version.
//
//   sections   the plan's headings: a question, a thread, a piece of evidence is anchored to one
//   trail      how it was made: what the planner read, searched, ran, asked, delegated (from its
//              conversation, through the neutral `Step`)
//   evidence   per section, the files it names that the planner actually read (none: a grilling hint)
//   diff       between two versions, between the last version the planner knows and the user's edits
//   messages   what goes to the planner: a question, "grill this plan", "apply this", "the user edited"
//   threads    questions and answers anchored to a section (Resolve / Ask again / Apply to plan)
#pragma once

#include "core/json.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace ed::plan {

// ---- sections ----
struct Section {
	std::string heading; // "" the text before the first heading ("Overview")
	int level = 0;       // 1..6 (# .. ######), 0 the preamble
	int line_begin = 0;  // 0-based, its heading line; [line_begin, line_end)
	int line_end = 0;
	std::string body;    // its lines (the heading included)
	// what lists show: the heading, else "Overview"
	std::string name() const { return heading.empty() ? std::string("Overview") : heading; }
};
// ATX headings (#..######) outside fenced code; a preamble with text before the first one is a section
std::vector<Section> parse_sections(std::string_view markdown);
// the section holding `line` (0-based), -1 none
int section_at_line(const std::vector<Section>& sections, int line);
// the section a name designates: the same heading (case and punctuation aside), else one that contains
// it / is contained in it (numbering "2." / "Step 2:" ignored); -1 none
int find_section(const std::vector<Section>& sections, std::string_view name);
// lower case, letters and digits, single spaces ("2. Roll-out plan!" -> "roll out plan")
std::string normalize_heading(std::string_view heading);
// the plan's title: its first H1, else its first heading, else its first line (at most 80 chars)
std::string plan_title(std::string_view markdown, std::string_view fallback = "Plan");

// ---- diff ----
struct DiffLine {
	char op = ' '; // ' ' same, '-' only in a, '+' only in b
	std::string text;
};
std::vector<DiffLine> diff_lines(std::string_view a, std::string_view b);
// "--- a\n+++ b\n@@ -1,3 +1,4 @@\n..." with `context` lines around each change; at most max_lines
// lines of hunks (then "… N more lines"); "" when the texts are the same
std::string unified_diff(std::string_view a, std::string_view b, std::string_view a_name, std::string_view b_name, int context = 2,
	size_t max_lines = 200);
// the same plan, line endings and trailing blanks aside
bool same_text(std::string_view a, std::string_view b);
// "+3 −1" of a diff
std::string diff_stat(std::string_view a, std::string_view b);

// ---- the trail: how the plan was made ----
// One item of the planner's conversation, as the editor holds it (session::Block, neutral)
struct Step {
	enum class Kind { User, Text, Tool, Approval };
	Kind kind = Kind::Tool;
	std::string tool;       // "Read", "Grep", "Bash", "Task", "AskUserQuestion", "ExitPlanMode", "Write"...
	std::string input_json; // the tool's input
	std::string result;     // the head of its output / the answer on an approval card
	std::string text;       // a message's text
	std::string agent;      // a subagent's type when it is one's
	bool failed = false;
	int block = -1;         // its index in the conversation (a click jumps there)
};
struct TrailItem {
	enum class Kind { Read, Search, Command, Web, Question, Subagent, Review, Plan, Edit, User, Other };
	Kind kind = Kind::Other;
	std::string title;  // "Read src/parser.c", "Search \"TODO\"", "git log -3"
	std::string detail; // a question's answer, a subagent's report head, a command's output head
	std::string path;   // a file it is about (absolute, '/' separators; "" none): clickable
	std::string pattern; // a search's pattern
	int block = -1;
	bool failed = false;
};
// cwd: the session's folder (paths shown relative to it)
std::vector<TrailItem> build_trail(const std::vector<Step>& steps, std::string_view cwd);
// "Read", "Search", ... (the icons' words)
const char* trail_kind_word(TrailItem::Kind kind);
// the files the trail read / listed / searched in (absolute), each once, in order
std::vector<std::string> trail_files(const std::vector<TrailItem>& trail);

// ---- evidence ----
// the file paths a text names: `src/x.cpp`, src/x.cpp:12, parser.c, ./a/b (no URLs), each once
std::vector<std::string> mentioned_paths(std::string_view text);
// `mention` (as a plan writes it) is `file` (absolute): the same path below cwd, a suffix of it, the same name
bool mention_matches(std::string_view mention, std::string_view file, std::string_view cwd);
struct Evidence {
	int section = -1;
	std::vector<std::string> files;    // files it names that the planner read (absolute)
	std::vector<std::string> searches; // patterns the planner searched for that it mentions
	std::vector<std::string> unread;   // files it names that the planner never read (as written)
	bool found() const { return !files.empty() || !searches.empty(); }
};
std::vector<Evidence> link_evidence(const std::vector<Section>& sections, const std::vector<TrailItem>& trail, std::string_view cwd);

// ---- where plans come from ----
// a plan file by its path: plan*.md / plano*.md / *-plan.md / *_plan.md, or any .md under plans/ planos/
// .plans/ (case-insensitive)
bool is_plan_path(std::string_view path);
// an ACP plan's entries ([{content, status}]) as a markdown checklist ("# Plan\n\n- [ ] a\n- [x] b\n")
std::string todos_markdown(const Json& todos, std::string_view title = "Plan");
// what makes two ACP plans the same plan: their entries' text, not their status
std::string todos_identity(const Json& todos);

// ---- what goes to the planner (each ends with "(plan-review ref <ref>)": its answer is found by it) ----
struct Ask {
	int version = 0;
	std::string section; // its heading ("" the whole plan)
	std::string quote;   // the text the user selected ("" none)
	std::string question;
	std::string ref;
};
std::string question_message(const Ask& ask);
// the structured "grill this plan" request; unverified: the sections without evidence
std::string grill_message(int version, const std::vector<std::string>& unverified, std::string_view ref);
// "apply this to the plan": the planner rewrites that part (a new version). file: the plan file ("" none)
std::string apply_message(int version, std::string_view section, std::string_view what, std::string_view file, std::string_view ref);
// the user edited the plan: ONE message with a compact unified diff (from_label: "v3", "v3+edits")
std::string edit_message(std::string_view from_label, std::string_view before, std::string_view after, std::string_view ref,
	size_t max_diff_lines = 120);
// the ref a message carries ("" none)
std::string message_ref(std::string_view message);
// a message of Plan Review (the chat may show it shorter)
inline bool is_review_message(std::string_view text) { return text.starts_with("[Plan Review]"); }

// ---- the grill's answer ----
struct GrillItem {
	std::string kind;    // assumption, unverified, risk, missing, alternative, question
	std::string section; // as the planner named it ("" none)
	std::string text;
};
// "- [risk] (Section: Rollout) text" lines (continuation lines joined); kinds normalized
std::vector<GrillItem> parse_grill(std::string_view answer);
// "Weak assumption", "Unverified", "Risk", "Missing step", "Alternative", "Open question"
std::string grill_kind_label(std::string_view kind);

// ---- the model ----
enum class Source { ExitPlanMode, File, AcpPlan };
const char* source_word(Source source); // "plan mode", "plan file", "plan"

struct Message {
	std::string who; // "you", "planner"
	std::string text;
	int64_t time = 0;
};
struct Thread {
	std::string id;
	std::string section; // the heading it is anchored to ("" the whole plan)
	std::string quote;   // the text it is about ("" none)
	std::string kind;    // "" a question of the user's; a grill item's kind
	std::vector<Message> messages;
	bool resolved = false;
	bool waiting = false; // a message went, its answer has not come
	int version = 0;      // the version it was asked on
};
struct Version {
	int n = 0;
	std::string text;
	std::string origin; // "planner", "approved", "user" (the edits approved)
	int64_t time = 0;
	std::string tool_id; // the call that made it ("" none): seen once
};

// The plan's state as the header says it
enum class State { Draft, Waiting, Updated, Approved };
const char* state_label(State state); // "Draft", "Waiting for planner", "Updated", "Approved"

struct Plan {
	std::string id;          // "<session key>" (an engine's plan) or "<session key>~<file name>"
	std::string session_key; // the planner's session
	std::string bot, engine, cwd, title;
	Source source = Source::ExitPlanMode;
	std::string file;        // the plan file (Source::File), absolute; "" none
	std::vector<Version> versions;
	std::vector<Thread> threads;
	std::string known;       // the text the planner knows (its last version, or the edits it was told)
	std::string known_label; // "v3", "v3+edits"
	bool notify = true;      // the user's edits go to the planner on save / close
	bool approved = false;
	bool unseen = false;     // a version came since the user last looked
	int64_t updated = 0;
	int thread_seq = 0;

	int latest() const { return versions.empty() ? 0 : versions.back().n; }
	const Version* version(int n) const;
	// a new version from the planner (or the user): false when it is the latest one again, or the
	// call `tool_id` made one already. The planner knows it.
	bool add_version(std::string text, std::string origin, int64_t time, std::string tool_id = {});
	// the user's text differs from what the planner knows
	bool edited(std::string_view text) const { return !same_text(text, known); }
	// the planner was told `text` (the user's edits): it knows it
	void told(std::string text);
	Thread& new_thread(std::string section, std::string quote, std::string kind, int version);
	Thread* thread(std::string_view id);
	State state() const;

	Json to_json() const;
	static Plan from_json(const Json& json);
};

} // namespace ed::plan
