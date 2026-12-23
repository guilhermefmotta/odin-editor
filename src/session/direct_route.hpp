// "@frontend fix the button": a message sent straight to a bot from any session's chat, routed by the
// EDITOR (flow/flow_center's direct()), never through the session's own model: no orchestrator turn, no
// workflow stages, no reviewer loops. docs/features.md "Message a bot directly".
//
// The rule (parse_direct):
//   - the message STARTS with a bot mention, else it is no direct message (the session's model gets it);
//   - it is split at each later bot mention that starts a request: at the start of a line or a sentence,
//     after a connector ("e", "and", ",", ";", "&") or right after another split mention. Each bot gets
//     the text up to the next split, its connectors trimmed at the edges ("e", "and", ",", ";", "&",
//     "também", "too"): "@frontend do X and @backend do Y" -> frontend "do X", backend "do Y";
//   - mentions with no text between them share the next text: "@frontend @backend do Y" -> both "do Y";
//   - a bot named inside a request as a reference ("compatível com o que o @backend fizer") does not split;
//     "\@backend" never splits (written "@backend" in the task);
//   - all of them run in parallel (the orchestrator's cap queues the rest); with several, each also gets
//     the whole message and what the others were asked as context (coordination_context);
//   - "@frontend" again in the same chat continues that bot's session (resumed); "@frontend!" starts a
//     fresh one;
//   - a mention with no task after it ("@frontend") is not sent: the composer keeps it.
// A mention matches a bot's id or its name, case-insensitively; "@frontend:" / "@frontend," count too.
//
// What the session's model learns of it (direct_note, notes_block): a compact note before its next user
// message (AgentSession's pending notes), since the editor owns the conversation.
//
// Pure (unit tested in tests/unit_direct_route.cpp).
#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ed::session {

// a bot that can be addressed: its id (what "@" writes) and its shown name
struct BotRef {
	std::string id, name;
};

struct DirectTarget {
	std::string id;     // the bot's id
	bool fresh = false; // "@id!": a new session of it, not the one this chat had
	bool operator==(const DirectTarget&) const = default;
};

struct DirectMessage {
	std::vector<DirectTarget> bots; // the bots, in the order first named, each once
	std::vector<std::string> tasks; // each one's task (as bots; "" none: not sent)
};

// the bot (index into `bots`) a mention's word names: its id, else its name (case-insensitive); -1 none
int match_bot(std::string_view word, const std::vector<BotRef>& bots);
// nullopt: not addressed to a bot (the session's model gets it)
std::optional<DirectMessage> parse_direct(std::string_view text, const std::vector<BotRef>& bots);
// a request's text without the connectors at its edges ("e faz X também" -> "faz X")
std::string trim_connectors(std::string_view text);
// the bot mentions that split the message (the composer's pills), [from, to) byte ranges of `text` ("!" included)
std::vector<std::pair<int, int>> direct_ranges(std::string_view text, const std::vector<BotRef>& bots);
// an "@" at byte `at` of the message would be a split mention: at its start (only blanks and bot mentions
// before it) or where a later request starts (what the @ list offers bots for)
bool leading_position(std::string_view text, int at, const std::vector<BotRef>& bots);
// what a bot of a message to several also gets (its context, not its task): the whole message and what the
// others were asked ("" for a message to one bot)
std::string coordination_context(std::string_view original, const DirectMessage& m, const std::string& bot);
// "Send to Review" of a direct run: the reviewer of the user's workflow, the first agent of a stage named
// review / revisão / QA ("" none: Maestro is asked)
std::string review_agent(const std::vector<std::pair<std::string, std::vector<std::string>>>& stages);

// the @ list's bots for what was typed after "@": the indices of `bots` that match (fzf's scoring over
// the id, the name and the role; the best of the three), best first; all of them in order for ""
struct BotOption {
	std::string id, name, role;
};
std::vector<size_t> rank_bots(std::string_view query, const std::vector<BotOption>& bots);

// One routed exchange as the session's model is told of it before its next message:
//   [Direct to @frontend] task: "fix the button" -> READY: Fixed the handler (2 files)
// `state`: "running", "done", "failed", "stopped"; `status`: the report's STATUS word ("" none); `report`:
// its summary (one line, cut)
std::string direct_note(const std::string& bot, std::string_view task, std::string_view state, std::string_view status, std::string_view report);
// the notes as one block before the user's message ("" none)
std::string notes_block(const std::vector<std::string>& notes);

} // namespace ed::session
