// Instant return to place (docs/plans/multitasking.md M6): a chat's place kept in the session's view state
// (session/view_state: scroll anchor, cards folded / opened by hand, turns, step groups, selection) and
// found again in a conversation read back after a restart (session/view_place: blocks by index and
// fingerprint), the recent places across workspaces (nav/place_model: Mru, kept as JSON), Back / Forward
// over sessions and workspaces (History), the switcher's fuzzy ranking (core/fuzzy).
#include "nav/place_model.hpp"
#include "session/agent_protocol.hpp"
#include "session/view_place.hpp"
#include "session/view_state.hpp"

#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(condition)                                                    \
	do {                                                                    \
		++g_checks;                                                         \
		if (!(condition)) {                                                 \
			++g_failures;                                                   \
			std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #condition); \
		}                                                                   \
	} while (0)

using ed::session::Block;
using ed::session::BlockRef;
using ed::session::ViewPlace;
using ed::session::ViewState;
namespace fs = std::filesystem;

Block make(Block::Kind kind, std::string text, std::string tool_id = {}) {
	Block b;
	b.kind = kind;
	b.text = std::move(text);
	b.tool_id = std::move(tool_id);
	if (kind == Block::Kind::Tool) {
		b.tool_name = "Bash";
		b.tool_arg = "make test " + b.tool_id;
	}
	b.collapsed = ed::session::default_collapsed(b);
	return b;
}

std::vector<Block> conversation(size_t turns) {
	std::vector<Block> out;
	for (size_t t = 0; t < turns; ++t) {
		out.push_back(make(Block::Kind::User, "question " + std::to_string(t)));
		out.push_back(make(Block::Kind::Thinking, "thinking about " + std::to_string(t)));
		out.push_back(make(Block::Kind::Tool, "", "toolu_" + std::to_string(t)));
		out.push_back(make(Block::Kind::Text, "answer " + std::to_string(t)));
	}
	return out;
}

void test_place_json() {
	ViewState s;
	s.draft = "half a thought";
	CHECK(s.place.empty() && !s.empty());
	s.place.following = false;
	s.place.top = { 412, 3141592653u };
	s.place.dy = 18.5f;
	s.place.cards = { { { 409, 27182818u }, false }, { { 3, 7u }, true } };
	s.place.turns = { { 380, 1618033u } };
	s.place.groups = { "toolu_01", "toolu_02" };
	s.place.selection = true;
	s.place.sel_from = { 412, 3141592653u };
	s.place.sel_from_offset = 0;
	s.place.sel_to = { 413, 2718u };
	s.place.sel_to_offset = 40;
	const std::optional<ViewState> back = ed::session::parse_view_state(ed::session::view_state_json(s));
	CHECK(back && back->draft == s.draft);
	CHECK(back && back->place == s.place);
	// only a place (no text): still kept, and given back
	ViewState place_only;
	place_only.place.following = false;
	place_only.place.top = { 5, 9u };
	CHECK(!place_only.empty() && place_only.text_empty());
	const auto again = ed::session::parse_view_state(ed::session::view_state_json(place_only));
	CHECK(again && !again->empty() && again->place.top == place_only.place.top && !again->place.following);
	// at the bottom with nothing opened: nothing to keep (M1's "no file")
	ViewState bottom;
	CHECK(bottom.empty());
	CHECK(ed::session::view_state_json(bottom).find("place") == std::string::npos);
	// a file of M1 (no place): read as before, following
	const auto m1 = ed::session::parse_view_state(R"({"draft":"x","queued":[]})");
	CHECK(m1 && m1->place.following && m1->place.empty());
	// a broken place: ignored, not the draft
	const auto broken = ed::session::parse_view_state(R"({"draft":"x","place":{"follow":false,"top":"no"}})");
	CHECK(broken && broken->draft == "x" && broken->place.following);
	// the file round trip (M1's helpers): the place survives a restart
	std::error_code ec;
	const fs::path config = fs::temp_directory_path() / "odin-places-test";
	fs::remove_all(config, ec);
	const fs::path file = ed::session::view_state_file(config, "1765960000-7");
	CHECK(ed::session::save_view_state(file, place_only) && fs::exists(file, ec));
	const auto taken = ed::session::take_view_state(file);
	CHECK(taken && taken->place == place_only.place && !fs::exists(file, ec));
	fs::remove_all(config, ec);
}

void test_find_block() {
	std::vector<Block> blocks = conversation(50); // 200 blocks
	const BlockRef ref = ed::session::block_ref(blocks, 101);
	CHECK(ed::session::resolve_block(blocks, ref) == 101u);
	// read back after a restart: a notice less before it (the "Saved session" one is not kept)
	std::vector<Block> shifted = blocks;
	shifted.erase(shifted.begin() + 40);
	CHECK(ed::session::resolve_block(shifted, ref) == 100u);
	// two more before it
	std::vector<Block> grown = blocks;
	grown.insert(grown.begin() + 10, make(Block::Kind::Notice, "Saved session · your next message continues it"));
	grown.insert(grown.begin() + 10, make(Block::Kind::Notice, "2 messages continued outside Odin added"));
	CHECK(ed::session::resolve_block(grown, ref) == 103u);
	// the conversation changed there: not found (no wrong card opened)
	std::vector<Block> other = conversation(50);
	other[101].text = "something else entirely";
	CHECK(!ed::session::resolve_block(other, ref));
	// out of reach, an empty conversation, past its end
	CHECK(!ed::session::resolve_block({}, ref));
	CHECK(ed::session::resolve_block(blocks, { 5000, ref.hash }) == 101u); // far from its index: still that block
	// read back after a restart: every thinking block gone (they are not kept): an answer has 26 fewer before
	// it; a thinking card itself is not found (nothing opened in its place)
	std::vector<Block> no_thinking;
	for (const Block& b : blocks) {
		if (b.kind != Block::Kind::Thinking) no_thinking.push_back(b);
	}
	CHECK(blocks[103].kind == Block::Kind::Text && ed::session::resolve_block(no_thinking, ed::session::block_ref(blocks, 103)) == 103u - 26u);
	CHECK(blocks[101].kind == Block::Kind::Thinking && !ed::session::resolve_block(no_thinking, ref));
	// the nearest of equal blocks wins
	std::vector<Block> twins = { make(Block::Kind::Notice, "same"), make(Block::Kind::User, "x"), make(Block::Kind::Notice, "same"),
		make(Block::Kind::User, "y"), make(Block::Kind::User, "z"), make(Block::Kind::Notice, "same") };
	CHECK(ed::session::resolve_block(twins, { 3, ed::session::block_fingerprint(twins[0]) }) == 2u);
	// a tool's fingerprint does not depend on its (streamed) output
	Block a = make(Block::Kind::Tool, "", "toolu_9"), b = a;
	b.result = "1000 lines of output";
	b.text = "done";
	CHECK(ed::session::block_fingerprint(a) == ed::session::block_fingerprint(b));
}

void test_cards() {
	std::vector<Block> blocks = conversation(10);
	CHECK(ed::session::card_overrides(blocks).empty()); // as read back: nothing by hand
	blocks[2].collapsed = false;  // a tool card opened
	blocks[5].collapsed = false;  // a thinking card opened
	Block failed = make(Block::Kind::Tool, "", "toolu_x");
	failed.state = Block::State::Failed;
	failed.collapsed = ed::session::default_collapsed(failed);
	CHECK(!failed.collapsed); // errors are worth seeing
	failed.collapsed = true;  // ... folded by hand
	blocks.push_back(failed);
	const auto cards = ed::session::card_overrides(blocks);
	CHECK(cards.size() == 3);
	// put back on the conversation read again (one notice less before them)
	std::vector<Block> fresh = conversation(10);
	Block failed_again = failed;
	failed_again.collapsed = false;
	fresh.push_back(failed_again);
	fresh.insert(fresh.begin(), make(Block::Kind::Notice, "notice"));
	ed::session::Conversation conv;
	conv.restore(fresh);
	CHECK(ed::session::apply_cards(conv, cards) == 3);
	CHECK(!conv.blocks()[3].collapsed && !conv.blocks()[6].collapsed && conv.blocks().back().collapsed);
	CHECK(ed::session::apply_cards(conv, cards) == 0); // already so
}

void test_mru() {
	using ed::nav::Mru;
	using ed::nav::Place;
	Mru mru(4);
	mru.touch({ "w1", "s1" }, 1);
	mru.touch({ "w2", "" }, 2);
	mru.touch({ "w2", "s2" }, 3);
	mru.touch({ "w1", "s1" }, 4); // back to the front
	CHECK(mru.entries().size() == 3 && mru.entries()[0].place == (Place{ "w1", "s1" }) && mru.entries()[0].used_ms == 4);
	CHECK(mru.entries()[1].place == (Place{ "w2", "s2" }) && mru.entries()[2].place == (Place{ "w2", "" }));
	// a session moved to another workspace: one entry, its workspace follows
	mru.touch({ "w3", "s2" }, 5);
	CHECK(mru.entries().size() == 3 && mru.entries()[0].place == (Place{ "w3", "s2" }));
	CHECK(mru.index_of({ "", "s2" }) == 0 && mru.index_of({ "w2", "" }) == 2 && mru.index_of({ "w9", "" }) == -1);
	mru.touch({ "w4", "" }, 6);
	mru.touch({ "w5", "" }, 7); // over the cap: the oldest goes
	CHECK(mru.entries().size() == 4 && mru.index_of({ "w2", "" }) == -1);
	mru.touch({}, 8); // nothing: ignored
	CHECK(mru.entries().size() == 4);
	// kept as JSON (survives a restart)
	Mru back(4);
	CHECK(back.from_json(mru.to_json()));
	CHECK(back.entries().size() == 4 && back.entries()[0].place == mru.entries()[0].place && back.entries()[3].used_ms == mru.entries()[3].used_ms);
	CHECK(!back.from_json("nope") && !back.from_json("{}"));
	CHECK(back.remove_session("s2") && !back.remove_session("s2"));
	CHECK(back.remove_workspace("w5") && back.entries().size() == 2);
}

void test_history() {
	using ed::nav::History;
	using ed::nav::Place;
	using ed::nav::Stop;
	auto stop = [](std::string ws, std::string s) {
		Stop out;
		out.place = { std::move(ws), std::move(s) };
		return out;
	};
	auto valid = [](const Place& p) { return p.session != "gone"; };
	History h;
	// A1 -> A2 -> workspace B (b1) -> back, back, forward
	Stop a1 = stop("A", "a1");
	ViewPlace scrolled;
	scrolled.following = false;
	scrolled.top = { 42, 1u };
	a1.chat = scrolled;
	h.left(a1);
	h.left(stop("A", "a2"));
	auto to = h.back(stop("B", "b1"), valid);
	CHECK(to && to->place == (Place{ "A", "a2" }));
	to = h.back(stop("A", "a2"), valid);
	CHECK(to && to->place == (Place{ "A", "a1" }) && to->chat && to->chat->top.index == 42); // its chat where it was
	CHECK(!h.back(stop("A", "a1"), valid));
	to = h.forward(stop("A", "a1"), valid);
	CHECK(to && to->place == (Place{ "A", "a2" }));
	to = h.forward(stop("A", "a2"), valid);
	CHECK(to && to->place == (Place{ "B", "b1" }));
	CHECK(!h.forward(stop("B", "b1"), valid));
	// a new place after Back: Forward is cleared
	h.back(stop("B", "b1"), valid);
	h.left(stop("A", "a2"));
	CHECK(h.forward_stops().empty());
	// gone (a removed session) and the place itself are skipped; the same place twice is one stop
	History g;
	g.left(stop("A", "a1"));
	g.left(stop("A", "gone"));
	g.left(stop("W", ""));
	g.left(stop("W", ""));
	CHECK(g.back_stops().size() == 3);
	to = g.back(stop("W", ""), valid); // W itself skipped, gone skipped
	CHECK(to && to->place == (Place{ "A", "a1" }));
	CHECK(g.forward_stops().size() == 1);
	// a workspace with no session in front is a place of its own
	CHECK(!(Place{ "W", "" }).same(Place{ "W", "w1" }) && (Place{ "W", "s" }).same(Place{ "X", "s" }));
}

void test_rank() {
	const std::vector<std::string> texts = { "Fix login bug  Payments  api  Maestro", "Payments", "Refactor the parser  Compiler  parser  Revi",
		"Release notes  Docs  site  Maestro" };
	auto order = ed::nav::rank(texts, "");
	CHECK(order == (std::vector<size_t>{ 0, 1, 2, 3 })); // no filter: the MRU order
	order = ed::nav::rank(texts, "pay");
	CHECK(order.size() == 2 && order[0] == 1); // the shorter match first, then the session of that workspace
	order = ed::nav::rank(texts, "rfp"); // fuzzy: Refactor ... parser
	CHECK(!order.empty() && order[0] == 2);
	order = ed::nav::rank(texts, "maestro !docs");
	CHECK(order == (std::vector<size_t>{ 0 }));
	CHECK(ed::nav::rank(texts, "zzz").empty());
	CHECK(ed::nav::rank(texts, "", 2).size() == 2);
}

} // namespace

int main() {
	test_place_json();
	test_find_block();
	test_cards();
	test_mru();
	test_history();
	test_rank();
	std::printf("%d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
