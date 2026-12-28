// The switch benchmark (docs/plans/multitasking.md M6, run by ctest: no window, no GPU). What returning to a
// place costs besides painting, on a 6,000-block session (Pain 2's measured case):
//
//   leave    the chat's place captured (scroll anchor, cards opened by hand, turns, selection) and written
//            to <config>/session-view/<key>.json (what a tab closing or Odin quitting does)
//   return   that file read and parsed, the place found again in the conversation read back after a
//            restart (its thinking blocks are not kept: a thousand fewer before it), the cards put back (what reopening the tab does)
//   reopen   a closed session's whole conversation read and parsed from the editor's history (the worker's
//            part of reopening it; Pain 2 measured 35 ms)
//   switcher the recent places touched and ranked for a two-letter filter over 500 places (core/fuzzy)
//   history  Back / Forward over 100 places
//
// Each is timed over many rounds; the run fails when one's 95th percentile is over its budget. The budgets
// are far above a laptop's numbers (a slow shared CI runner must pass) but well under what a user feels:
// `bench_switch --strict` uses tight ones (16 ms, a frame) to compare locally.
#include "nav/place_model.hpp"
#include "session/agent_protocol.hpp"
#include "session/session_history.hpp"
#include "session/view_place.hpp"
#include "session/view_state.hpp"
#include "core/files.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <string>
#include <system_error>
#include <vector>

namespace {

using ed::session::Block;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

std::vector<Block> big_conversation(size_t blocks) {
	std::vector<Block> out;
	out.reserve(blocks);
	for (size_t i = 0; out.size() < blocks; ++i) {
		Block u;
		u.kind = Block::Kind::User;
		u.text = "Please look at module " + std::to_string(i) + " and fix the failing test in it; then run the suite again.";
		out.push_back(u);
		Block t;
		t.kind = Block::Kind::Thinking;
		t.text = "The test fails because the parser drops the last token of line " + std::to_string(i) + ".";
		t.collapsed = true;
		out.push_back(t);
		Block tool;
		tool.kind = Block::Kind::Tool;
		tool.tool_name = "Bash";
		tool.tool_arg = "make test MODULE=" + std::to_string(i);
		tool.tool_id = "toolu_" + std::to_string(i);
		tool.result = std::string(600, 'x');
		tool.state = Block::State::Done;
		tool.collapsed = true;
		out.push_back(tool);
		Block a;
		a.kind = Block::Kind::Text;
		a.text = "Fixed: the parser kept the token. **All tests pass** now.\n\n```cpp\nint x = " + std::to_string(i) + ";\n```";
		a.collapsed = false;
		out.push_back(a);
	}
	out.resize(blocks);
	return out;
}

struct Stat {
	const char* name;
	double budget_ms;
	std::vector<double> ms;
	double pct(double p) const {
		std::vector<double> s = ms;
		std::sort(s.begin(), s.end());
		return s.empty() ? 0.0 : s[std::min(s.size() - 1, static_cast<size_t>(p * static_cast<double>(s.size())))];
	}
};

template <typename F> void time_it(Stat& stat, int rounds, F&& f) {
	for (int i = 0; i < rounds; ++i) {
		const auto t0 = Clock::now();
		f(i);
		stat.ms.push_back(std::chrono::duration<double, std::milli>(Clock::now() - t0).count());
	}
}

} // namespace

int main(int argc, char** argv) {
	const bool strict = argc > 1 && std::strcmp(argv[1], "--strict") == 0;
	std::error_code ec;
	const fs::path dir = fs::temp_directory_path() / "odin-bench-switch";
	fs::remove_all(dir, ec);
	fs::create_directories(dir, ec);

	const std::vector<Block> blocks = big_conversation(6000);
	ed::session::Conversation live;
	live.restore(blocks);
	// what the user did in it: scrolled up, opened 30 cards, opened a turn, selected a line
	for (size_t i = 2; i < 6000 && i < 2 + 30 * 40; i += 40) live.block(i).collapsed = false;
	ed::session::ViewPlace place;
	place.following = false;
	place.top = ed::session::block_ref(live.blocks(), 4123);
	place.dy = 31.0f;
	place.turns = { ed::session::block_ref(live.blocks(), 4120) };
	place.groups = { "toolu_1030" };
	place.selection = true;
	place.sel_from = place.sel_to = ed::session::block_ref(live.blocks(), 4124);
	place.sel_to_offset = 20;

	// read back after a restart: what the editor's history keeps (no thinking blocks: 1,031 fewer before the place)
	std::vector<Block> read_back;
	for (const Block& b : blocks) {
		if (ed::session::history_kept(b)) read_back.push_back(b);
	}
	const fs::path view_file = ed::session::view_state_file(dir, "1765960000-1");
	const fs::path history = dir / "history.jsonl";
	ed::session::write_history(history, blocks);

	Stat leave{ "leave (capture + write the view state)", strict ? 16.0 : 150.0, {} };
	Stat back{ "return (read + resolve + put back)", strict ? 16.0 : 150.0, {} };
	Stat reopen{ "reopen (read + parse 6000-block history)", strict ? 120.0 : 1500.0, {} };
	Stat switcher{ "switcher (touch + rank 500 places)", strict ? 16.0 : 150.0, {} };
	Stat hist{ "history (100 places, back x50, forward x50)", strict ? 4.0 : 50.0, {} };

	bool ok_resolve = true;
	time_it(leave, 60, [&](int) {
		ed::session::ViewState s;
		s.draft = "half a thought";
		s.place = place;
		s.place.cards = ed::session::card_overrides(live.blocks());
		ed::session::save_view_state(view_file, s);
	});
	time_it(back, 60, [&](int) {
		if (!fs::exists(view_file, ec)) {
			ed::session::ViewState s;
			s.place = place;
			s.place.cards = ed::session::card_overrides(live.blocks());
			ed::session::save_view_state(view_file, s);
		}
		const auto s = ed::session::take_view_state(view_file);
		ed::session::Conversation conv;
		conv.restore(read_back);
		const auto top = s ? ed::session::resolve_block(conv.blocks(), s->place.top) : std::nullopt;
		const size_t cards = s ? ed::session::apply_cards(conv, s->place.cards) : 0;
		ok_resolve = ok_resolve && top && *top == 3092 && cards == 30;
	});
	time_it(reopen, 8, [&](int) {
		std::string text;
		ed::files::read(history, text);
		const std::vector<Block> parsed = ed::session::parse_history(text);
		ok_resolve = ok_resolve && parsed.size() == read_back.size();
	});
	std::vector<std::string> texts;
	ed::nav::Mru mru(500);
	for (int i = 0; i < 500; ++i) {
		texts.push_back("Session " + std::to_string(i) + " fix the parser  Workspace " + std::to_string(i % 12) + "  api-" + std::to_string(i % 7) + "  Maestro");
		mru.touch({ "w" + std::to_string(i % 12), "s" + std::to_string(i) }, i);
	}
	time_it(switcher, 200, [&](int i) {
		mru.touch({ "w1", "s" + std::to_string(i % 500) }, 1000 + i);
		const auto order = ed::nav::rank(texts, i % 2 ? "pa" : "w3 fix");
		ok_resolve = ok_resolve && !order.empty();
	});
	time_it(hist, 200, [&](int) {
		ed::nav::History h;
		for (int k = 0; k < 100; ++k) {
			ed::nav::Stop s;
			s.place = { "w" + std::to_string(k % 5), "s" + std::to_string(k) };
			if (k % 10 == 0) s.chat = place;
			h.left(std::move(s));
		}
		ed::nav::Stop here;
		here.place = { "w0", "here" };
		for (int k = 0; k < 50; ++k) {
			auto to = h.back(here, [](const ed::nav::Place&) { return true; });
			if (to) here = *to;
		}
		for (int k = 0; k < 50; ++k) {
			auto to = h.forward(here, [](const ed::nav::Place&) { return true; });
			if (to) here = *to;
		}
	});

	bool pass = ok_resolve;
	if (!ok_resolve) std::printf("FAILED: a place was not found again / a parse was short\n");
	for (const Stat* s : { &leave, &back, &reopen, &switcher, &hist }) {
		const double p50 = s->pct(0.5), p95 = s->pct(0.95);
		const bool ok = p95 <= s->budget_ms;
		pass = pass && ok;
		std::printf("%-48s p50 %8.3f ms  p95 %8.3f ms  budget %7.1f ms  %s\n", s->name, p50, p95, s->budget_ms, ok ? "ok" : "OVER");
	}
	fs::remove_all(dir, ec);
	std::printf("%s\n", pass ? "bench_switch: pass" : "bench_switch: FAILED");
	return pass ? 0 : 1;
}
