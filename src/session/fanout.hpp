// One message to several engines of a session (docs/plans/multi-engine-sessions.md, M3 / M4): the pure part.
//
// A message sent through AgentView::send_to_lanes and everything its engines say to it share a fan-out id
// (Block::fanout). They are shown together under the message, one card an engine (session/chat_fanout.cpp).
// The user may pick one of the answers: a block of its own (Block::Kind::Pick), kept in the history like any
// other and told to every engine with its next message (session_history: delta_handoff).
//
// Also here: "@codex @claude ..." at the start of a message, and when a bot's own fan-out is refused.
// Unit tested in tests/unit_lanes.cpp.
#pragma once

#include "session/agent_protocol.hpp"
#include "session/direct_route.hpp"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace ed::session {

// ---- a message and its answers ----
struct Fanout {
	static constexpr size_t kNone = static_cast<size_t>(-1);
	struct Lane {
		std::string engine, model;
		std::vector<size_t> blocks;   // what it said to this message, in order
		size_t answer = kNone;        // its last words (Text, not one of its bots' reports)
		bool failed = false;          // it ended on an error
	};
	std::string id;
	size_t ask = kNone;       // the message (kNone: older than the part of the conversation shown)
	std::vector<Lane> lanes;  // as the message names them, then any other that answered
	std::string picked;       // the engine whose answer the user chose ("" none: all are kept)
	// a choice to make: several engines, one of them answered
	bool can_pick() const;
};
// every fan-out of a conversation, in the order of their messages
std::vector<Fanout> fanouts_of(const std::vector<Block>& blocks);

// ---- "@codex @claude do x" ----
struct EngineRef {
	std::string id, name; // "agy", "Antigravity"
};
struct EngineMentions {
	std::vector<std::string> engines; // ids, each once, as written ("@all": every one of `all`)
	std::string text;                 // the message without them
	std::string shadowed;             // the first word that names a bot and an engine: the bot's (the caller says so once)
	std::string bot;                  // a bot named after engines: one message goes to engines or to bots
};
// The engines a message starts with. A bot of the same name wins: nothing is taken from there on.
EngineMentions engine_mentions(std::string_view text, const std::vector<EngineRef>& engines, const std::vector<BotRef>& bots, const std::vector<std::string>& all);

// ---- a bot asks the other engines (MCP session_fanout) ----
struct FanoutAsk {
	std::string caller;               // the engine that asks
	std::string answering;            // the fan-out its turn answers ("" an ordinary turn)
	size_t asked = 0;                 // what it asked in this turn already
	std::vector<std::string> targets; // who it asks, itself left out
	std::vector<std::string> unknown; // named, not in the session
	std::string text;
};
inline constexpr size_t kMaxAsksPerTurn = 5;
// why it is refused ("" it goes): never from a turn that a fan-out started, so engines cannot ask each other in circles
std::string fanout_refusal(const FanoutAsk& ask);

} // namespace ed::session
