// A message typed while the session works (docs/plans/multitasking.md B4, "parallel instead of queues").
// The Send button becomes a split button; what it does is one of:
//
//   Run in parallel (Enter, the default): a fork of the chat starts NOW, a sibling run in the same
//     workspace / folder, on the same engine, model and bot, seeded from the conversation the editor
//     keeps (any engine: Claude Code, Codex and the other ACP agents). It runs as a delegation of this
//     chat (flow/flow_fork.cpp): its card in the chat (live, then its report, Open / Stop / Send to
//     Review / Merge into this chat), the file claims and the per-folder limit like any bot's run, a
//     note to the chat's next turn when it ends.
//   Steer (Mod+Enter): written into the running turn (Claude Code reads it at its next step); an
//     engine with no mid-turn input (ACP) cannot.
//   Queue (Alt+Enter): held by Odin, each message its own turn when the one at work ends; kept on disk
//     (session/view_state) until sent.
//   Interrupt & send (the menu only): the turn at work stops (what it did is kept), then the message goes.
//
// `[ai] busy_send = parallel | steer | queue` picks what Enter does. Pure (unit tested in
// tests/unit_session_history.cpp).
#pragma once

#include "session/agent_protocol.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ed::session {

enum class BusySend : uint8_t { Parallel, Steer, Queue, Interrupt };

std::string_view busy_send_name(BusySend b);           // "parallel", "steer", "queue", "interrupt"
std::optional<BusySend> parse_busy_send(std::string_view text);
std::string_view busy_send_label(BusySend b);          // "Run in parallel", "Steer", "Queue", "Interrupt & Send"

// what a message typed while the session works does: `asked` (a key or the menu: `chosen`; Enter: the
// setting), the session waiting for the user (a permission, a question) or not, its engine taking a
// message mid-turn or not. `blocked`: not done, why (shown; the composer keeps the text).
struct BusyChoice {
	BusySend action = BusySend::Parallel;
	std::string blocked;
};
BusyChoice busy_choice(BusySend asked, bool chosen, bool waiting, bool can_steer, std::string_view engine_name);

// ---- the fork ----
struct ForkInfo {
	std::string title;       // the chat's title ("" none)
	std::string bot;         // its bot's name ("Maestro")
	std::string engine;      // "Claude Code"
	std::string cwd;
	std::vector<std::string> editing; // the files the chat is editing now (its claims), absolute or relative
	// the chat's other parallel runs (the sibling forks), oldest first: a fork sees what they asked and,
	// once they ended, what they answered (its links always kept), so no run of the chat is left blind
	struct Sibling {
		std::string task;
		std::string state;  // "running", "done", "failed", "stopped"
		std::string answer; // its report ("" running)
	};
	std::vector<Sibling> siblings;
};
// what the fork is told of the chat it was forked from (the delegation's context, kept under 6000
// characters): that it runs beside the chat, what the chat is doing now, the files it is editing, and
// the conversation so far (the first request, the latest exchanges, the files changed), the chat's other
// parallel runs and their answers, newest kept when room runs out
std::string fork_context(const std::vector<Block>& blocks, const ForkInfo& info, size_t max_chars = 7000);
// the http(s) links of a text, in order, each once (a report's links survive any clip)
std::vector<std::string> text_links(std::string_view text, size_t max = 8);
// the fork's title: "↳ <the head of the message>"
std::string fork_title(std::string_view message);
// the note the chat's next turn gets of a fork (never mid-turn): "running", "done", "failed", "stopped"
std::string fork_note(std::string_view task, std::string_view state, std::string_view summary, const std::vector<std::string>& files);
// what a fork still at work is told when a sibling run of the same chat ends ("done", "failed", "stopped"):
// what the sibling was asked, how it ended, the files it changed and its answer (its links always kept).
// Written into the fork's turn at work (steer), else a note before its next message (flow/flow_fork.cpp)
std::string fork_sibling_note(std::string_view task, std::string_view state, std::string_view summary, const std::vector<std::string>& files);
// the chat's files the message names (by path or file name): the fork may wait on them
std::vector<std::string> fork_overlap(std::string_view message, const std::vector<std::string>& editing);
// "Merge into this chat": the fork's answer as a quoted block ("> " lines) with where it came from
std::string fork_quote(std::string_view answer, std::string_view task);

// ---- the queue: one turn per message, edited and reordered in its sheet ----
// the item at `from` moved by `delta` places (clamped); false: nothing moved
template <typename T>
bool queue_move(std::vector<T>& items, size_t from, int delta) {
	if (from >= items.size() || delta == 0) return false;
	const long long to_signed = static_cast<long long>(from) + delta;
	const size_t to = to_signed < 0 ? 0 : static_cast<size_t>(std::min<long long>(to_signed, static_cast<long long>(items.size()) - 1));
	if (to == from) return false;
	T item = std::move(items[from]);
	items.erase(items.begin() + static_cast<std::ptrdiff_t>(from));
	items.insert(items.begin() + static_cast<std::ptrdiff_t>(to), std::move(item));
	return true;
}

// the marks of a user message (Block::agent, never a bot id): sent while the turn worked (steered),
// run in parallel (a fork of the chat)
inline constexpr std::string_view kSteerMark = "~steer";
inline constexpr std::string_view kForkMark = "~parallel";

} // namespace ed::session
