// A session on several engines (docs/plans/multi-engine-sessions.md, M1 / M2), the pure parts: who said a
// block, kept in the history's lines; the record's lanes, both ways between Odin versions; what a lane has
// not seen (delta_handoff); a lane's blocks copied on screen, and a lane becoming the one on screen.
// Run by unit_session_history.
#include "core/files.hpp"
#include "session/agent_protocol.hpp"
#include "session/fanout.hpp"
#include "session/handoff.hpp"
#include "session/lanes.hpp"
#include "session/session_history.hpp"
#include "session/session_model.hpp"

#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(condition)                                                                  \
	do {                                                                                  \
		++g_checks;                                                                       \
		if (!(condition)) {                                                               \
			++g_failures;                                                                 \
			std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #condition); \
		}                                                                                 \
	} while (0)

namespace fs = std::filesystem;
using namespace ed;
using session::Block;
using session::Conversation;
using Kind = Block::Origin::Kind;

bool has(const std::string& text, const std::string& piece) { return text.find(piece) != std::string::npos; }

std::string named(const std::string& e) { return e == "codex" ? "Codex" : e == "claude" ? "Claude Code" : e; }

Block user(const std::string& text, std::vector<std::string> to) {
	Block b;
	b.kind = Block::Kind::User;
	b.text = text;
	b.origin.kind = Kind::User;
	b.to = std::move(to);
	b.state = Block::State::Done;
	return b;
}
Block says(const std::string& engine, const std::string& text, const std::string& model = {}) {
	Block b;
	b.kind = Block::Kind::Text;
	b.text = text;
	b.origin = { Kind::Engine, engine, model };
	b.state = Block::State::Done;
	return b;
}
Block edits(const std::string& engine, const std::string& path, const std::string& label) {
	Block b;
	b.kind = Block::Kind::Tool;
	b.tool_name = "Edit";
	b.tool_arg = path;
	b.label = label;
	b.origin = { Kind::Engine, engine, {} };
	b.state = Block::State::Done;
	return b;
}

void test_origin_lines() {
	Block b = says("codex", "hi", "gpt-5");
	b.fanout = "f1";
	auto back = session::parse_history_line(session::history_line(b));
	CHECK(back && back->origin == b.origin && back->fanout == "f1" && back->to.empty());
	const Block u = user("go", { "claude", "codex" });
	back = session::parse_history_line(session::history_line(u));
	CHECK(back && back->origin.kind == Kind::User && back->to == u.to);
	// a block with no origin writes the line an older Odin wrote; such a line loads with none
	Block old;
	old.kind = Block::Kind::Text;
	old.text = "x";
	CHECK(session::history_line(old) == R"({"k":"text","t":"x"})");
	back = session::parse_history_line(R"({"k":"text","t":"x"})");
	CHECK(back && back->origin.kind == Kind::Unknown && back->to.empty());

	// a conversation stamps what comes in it
	Conversation c;
	c.set_origin("codex", "gpt-5");
	c.set_fanout("f2");
	c.add_user("question");
	c.add_notice("a notice");
	c.apply_line(R"({"type":"assistant","message":{"id":"m1","role":"assistant","content":[{"type":"text","text":"answer"}]}})");
	CHECK(c.size() == 3);
	CHECK(c.blocks()[0].origin.kind == Kind::User && c.blocks()[0].to == std::vector<std::string>{ "codex" } && c.blocks()[0].fanout == "f2");
	CHECK(c.blocks()[1].origin.kind == Kind::Editor && c.blocks()[1].fanout.empty());
	CHECK((c.blocks()[2].origin == Block::Origin{ Kind::Engine, "codex", "gpt-5" }) && c.blocks()[2].fanout == "f2");
	CHECK(c.blocks()[0].uid != 0 && c.blocks()[0].uid != c.blocks()[2].uid);
}

void test_record() {
	const fs::path dir = fs::temp_directory_path() / "odin-lanes-test";
	std::error_code error;
	fs::remove_all(dir, error);
	fs::create_directories(dir, error);
	const fs::path file = dir / "sessions.tsv";

	// an old file: one lane, written back as it was
	const std::string old = "session\t1-1\t/repo\tid-c\t\tstopped\t1\t2\tFix\t\t\t/repo\topus\tplan\t\tcodex\n";
	files::write(file, "# header\n" + old);
	auto records = session::load_records(file);
	CHECK(records.size() == 1 && records[0].lanes.empty());
	auto lanes = session::lanes_of(records.at(0));
	CHECK(lanes.size() == 1 && lanes[0].engine == "codex" && lanes[0].session_id == "id-c" && lanes[0].model == "opus" && lanes[0].mode == "plan" &&
		lanes[0].primary && lanes[0].synced < 0);
	CHECK(session::record_block(records[0]).starts_with(old) && !has(session::record_block(records[0]), "\nlane\t"));

	// two lanes: the old fields are the primary's; both come back
	session::LaneBook book(lanes);
	CHECK(book.add("claude", "sonnet", "default") && !book.add("claude") && book.size() == 2);
	book.find("claude")->session_id = "id-a";
	book.find("claude")->synced = 7;
	book.find("claude")->notes = "abc";
	CHECK(book.make_primary("claude") && !book.make_primary("claude") && !book.make_primary("agy"));
	session::set_lanes(records[0], book.all());
	CHECK(records[0].engine.empty() && records[0].claude_id == "id-a" && records[0].model == "sonnet" && records[0].mode == "default");
	session::save_records(file, records);
	std::string text;
	files::read(file, text);
	CHECK(has(text, "lane\tcodex\topus\tplan\tid-c\t\t0\t\n") && has(text, "lane\tclaude\tsonnet\tdefault\tid-a\t7\t1\tabc\n"));
	records = session::load_records(file);
	CHECK(records.size() == 1 && records[0].lanes == book.all());
	CHECK(session::record_of_engine_id(records, "id-c") == &records[0] && session::record_of_engine_id(records, "id-a") == &records[0]);
	// another window's copy of the record keeps its lane lines
	CHECK(has(session::merge_records_text({}, {}, text), "lane\tcodex\t"));

	// an older Odin wrote the record (no lane lines, another engine): what it says holds
	std::string without;
	for (size_t at = 0; at < text.size();) {
		const size_t nl = text.find('\n', at);
		if (text.compare(at, 5, "lane\t") != 0) without += text.substr(at, nl - at + 1);
		at = nl + 1;
	}
	files::write(file, without);
	records = session::load_records(file);
	CHECK(records.size() == 1 && records[0].lanes.empty() && records[0].claude_id == "id-a");
	// lane lines that disagree with the old fields: the old fields win for the primary
	files::write(file, old + "lane\tclaude\t\t\tid-x\t3\t1\t\nlane\tcodex\tstale\t\tstale\t4\t0\t\n");
	records = session::load_records(file);
	lanes = session::lanes_of(records.at(0));
	CHECK(lanes.size() == 2 && lanes[1].primary && lanes[1].session_id == "id-c" && lanes[1].model == "opus" && lanes[1].synced == 4 && !lanes[0].primary);

	// removing: the last one stays; the primary gone, another takes over
	session::LaneBook b2(lanes);
	const auto gone = b2.remove("codex");
	CHECK(gone && gone->session_id == "id-c" && b2.primary().engine == "claude" && !b2.remove("claude"));
	fs::remove_all(dir, error);

	CHECK(session::lane_key("1-1", "codex") == "1-1#codex" && session::session_of("1-1#codex") == "1-1" && session::session_of("1-1") == "1-1");
	std::vector<std::string> unknown;
	const session::LaneBook b3(lanes);
	CHECK((session::pick_lanes("codex+agy", b3, &unknown) == std::vector<std::string>{ "codex" }) && unknown == std::vector<std::string>{ "agy" });
	CHECK(session::pick_lanes("all", b3).size() == 2);

	// where the engines of a message work: told to edit, a worktree each; a question or a plan, the same folder
	for (const char* t : { "fix the login", "Please add a test for it", "Can you rename foo to bar?", "Look at the crash, then fix it", "Explain it and refactor the parser",
			 "- update the docs\n- bump the version", "The build fails.\nCorrect it", "corrija o login", "Por favor, adicione um teste", "voc\xC3\xAA pode remover isso?",
			 "Analise o erro e corrija", "implement it, but do not touch the tests" })
		CHECK(session::told_to_edit(t));
	for (const char* t : { "", "what does this do?", "How do I add a test and remove the old one?", "Explain the parser", "review the last commit", "why is it slow? is it the cache?",
			 "Do not change anything, only tell me what is wrong", "como adicionar um teste?", "O que muda aqui?", "Explique o que essa fun\xC3\xA7\xC3\xA3o faz", "plan the migration" })
		CHECK(!session::told_to_edit(t));
	session::FolderFacts facts{ 2, true, false, "ask" };
	CHECK(session::default_folders(facts, "fix it") == session::LaneFolders::Worktrees && session::default_folders(facts, "what is it?") == session::LaneFolders::Same);
	facts.setting = "never";
	CHECK(session::default_folders(facts, "fix it") == session::LaneFolders::Same);
	facts.setting = "always";
	CHECK(session::default_folders(facts, "what is it?") == session::LaneFolders::Worktrees);
	facts.plan = true;
	CHECK(session::default_folders(facts, "fix it") == session::LaneFolders::Same);
	for (const session::FolderFacts& f : { session::FolderFacts{ 1, true, false, "always" }, session::FolderFacts{ 2, false, false, "always" } })
		CHECK(session::default_folders(f, "fix it") == session::LaneFolders::Same);
	CHECK(session::text_mark(" \n").empty() && session::text_mark("a\n") == session::text_mark("a") && session::text_mark("a") != session::text_mark("b"));
}

void test_delta() {
	session::DeltaOptions o;
	o.name = named;
	std::vector<Block> all = {
		user("first", { "claude", "codex" }),
		says("codex", "codex one", "gpt-5"),
		says("claude", "claude one", "opus"),
		user("only claude", { "claude" }),
		edits("claude", "src/a.cpp", "Edit a.cpp (+3 \xE2\x88\x92" "1)"),
		edits("claude", "src/a.cpp", "Edit a.cpp (+2 \xE2\x88\x92" "0)"),
		edits("codex", "src/mine.cpp", "Edit mine.cpp (+1 \xE2\x88\x92" "1)"),
		says("claude", "claude two", "opus"),
		user("now codex", { "codex" }),
	};
	session::Delta d = session::delta_handoff(all, 1, "codex", o);
	CHECK(d.next == all.size());
	CHECK(has(d.text, "Claude Code (opus) answered:\nclaude one") && has(d.text, "claude two"));
	CHECK(has(d.text, "The user wrote to Claude Code:\nonly claude"));
	CHECK(has(d.text, "Files changed by Claude Code:\n- src/a.cpp (+5 \xE2\x88\x92" "1)"));
	// never its own words or files, never a message it got
	CHECK(!has(d.text, "codex one") && !has(d.text, "mine.cpp") && !has(d.text, "first") && !has(d.text, "now codex"));
	CHECK(d.text.starts_with("<odin-context>\n") && d.text.ends_with("</odin-context>\n\n"));
	// seen: nothing again
	CHECK(session::delta_handoff(all, d.next, "codex", o).text.empty());
	// the other side
	d = session::delta_handoff(all, 1, "claude", o);
	CHECK(has(d.text, "Codex (gpt-5) answered:\ncodex one") && has(d.text, "mine.cpp") && !has(d.text, "claude one") && has(d.text, "now codex"));
	// one lane alone: never anything
	CHECK(session::delta_handoff({ user("a", { "claude" }), says("claude", "b") }, 0, "claude", o).text.empty());

	// an answer still being written waits for the next message, whole
	std::vector<Block> live = { user("q", { "claude", "codex" }), says("claude", "done part"), says("claude", "half of") };
	live[2].state = Block::State::Running;
	live[2].streamed = true;
	live.push_back(user("next", { "codex" }));
	o.working = { "claude" };
	d = session::delta_handoff(live, 1, "codex", o);
	CHECK(d.next == 2 && has(d.text, "done part") && !has(d.text, "half of") && has(d.text, "still at work"));
	live[2].text = "half of it, and the rest";
	live[2].state = Block::State::Done;
	o.working.clear();
	d = session::delta_handoff(live, d.next, "codex", o);
	CHECK(d.next == live.size() && has(d.text, "half of it, and the rest") && !has(d.text, "done part") && !has(d.text, "next"));

	// the pinned notes, only when they changed
	o.notes = "Never touch the lexer";
	// a message of its own still waiting: told up to it (what follows may answer it), the rest next time
	std::vector<Block> waits{ says("claude", "one"), user("both", { "claude", "codex" }), says("claude", "two") };
	waits[1].uid = 77;
	session::DeltaOptions later = o;
	later.notes.reset();
	later.later = { 77 };
	d = session::delta_handoff(waits, 0, "codex", later);
	CHECK(has(d.text, "one") && !has(d.text, "two") && d.next == 1);
	later.later.clear();
	d = session::delta_handoff(waits, d.next, "codex", later);
	CHECK(has(d.text, "two") && !has(d.text, "one") && !has(d.text, "both") && d.next == 3);
	d = session::delta_handoff({}, 0, "codex", o);
	CHECK(has(d.text, "Never touch the lexer"));
	o.notes = "";
	CHECK(has(session::delta_handoff({}, 0, "codex", o).text, "removed the notes"));
	o.notes.reset();
	// a flood: the latest part, the file named
	o.total_max = 50;
	o.history_file = "/h.jsonl";
	d = session::delta_handoff({ says("claude", std::string(100, 'a')), says("claude", "last") }, 0, "codex", o);
	CHECK(has(d.text, "last") && !has(d.text, "aaaa") && has(d.text, "/h.jsonl"));

	CHECK(session::kept_position(all, 2) == 2 && session::kept_position(all, -1) == all.size() && session::kept_count(all, 3) == 3);

	// the seed of a lane that joins while another works: up to what is still written
	size_t next = 0;
	std::vector<Block> s = { user("a", { "claude" }), says("claude", "b"), user("c", { "claude" }), says("claude", "wri"), user("mine", { "codex" }) };
	s[3].state = Block::State::Running;
	s[3].streamed = true;
	for (size_t i = 0; i < s.size(); ++i) s[i].uid = i + 1;
	auto range = session::seed_range(s, "codex", 5, { "claude" }, next);
	CHECK(next == 3 && session::seed_blocks(range).size() == 3);
	CHECK(session::seed_range(s, "codex", 0, { "claude" }, next).size() == range.size() && next == 3);
	CHECK(session::skip_known(all, 1, "codex") == 2 && session::skip_known(all, 8, "codex") == 9 && session::skip_known(all, 8, "claude") == 8);
	session::HandoffInfo info;
	info.from_engine = "Claude Code";
	info.to_engine = "Codex";
	info.joined = true;
	info.name = named;
	const std::string seed = session::seed_handoff(range, info, {});
	CHECK(has(seed, "You (Codex) join") && has(seed, "## Claude Code\n\nb") && !has(seed, "mine") && !has(seed, "wri\n"));
}

const char* kAnswer = R"({"type":"assistant","message":{"id":"x1","role":"assistant","content":[{"type":"text","text":"from codex"}]}})";
const char* kAsk =
	R"({"type":"control_request","request_id":"r1","request":{"subtype":"can_use_tool","tool_name":"Bash","input":{"command":"ls"},"tool_use_id":"t9"}})";

void test_mirror() {
	Conversation screen, lane;
	screen.set_origin("claude");
	lane.set_origin("codex", "gpt-5");
	screen.add_user("both");
	screen.apply_line(R"({"type":"assistant","message":{"id":"m1","role":"assistant","content":[{"type":"tool_use","id":"t1","name":"Bash","input":{"command":"make"}}]}})");
	session::LaneMirror mirror;
	lane.apply_line(kAnswer);
	lane.apply_line(kAsk);
	CHECK(mirror.sync(lane, screen, "codex", "k#codex", "Codex"));
	CHECK(!mirror.sync(lane, screen, "codex", "k#codex", "Codex")); // nothing new
	CHECK(screen.size() == 4);
	size_t text = 0, ask = 0;
	for (size_t i = 0; i < screen.size(); ++i) {
		if (screen.blocks()[i].text == "from codex") text = i;
		if (screen.blocks()[i].kind == Block::Kind::Approval) ask = i;
	}
	CHECK(text && screen.blocks()[text].lane == "codex" && screen.blocks()[text].origin.model == "gpt-5");
	CHECK(ask && screen.blocks()[ask].forward_key == "k#codex" && screen.blocks()[ask].forward_id == "r1");
	// the screen's own engine ends its turn: the lane's prompt still waits, its tool result finds its call
	screen.apply_line(R"({"type":"user","message":{"role":"user","content":[{"type":"tool_result","tool_use_id":"t1","content":"ok"}]}})");
	screen.settle();
	bool waits = false;
	for (const Block& b : screen.blocks())
		if (b.kind == Block::Kind::Approval) waits = b.answer == Block::Answer::Pending;
	CHECK(waits);
	// answered in the lane: said on screen
	for (size_t i = 0; i < lane.size(); ++i) {
		if (lane.blocks()[i].kind != Block::Kind::Approval) continue;
		lane.block(i).answer = Block::Answer::Allowed;
		++lane.block(i).revision;
	}
	CHECK(mirror.sync(lane, screen, "codex", "k#codex", "Codex"));
	waits = false;
	for (const Block& b : screen.blocks()) waits = waits || (b.kind == Block::Kind::Approval && b.answer == Block::Answer::Pending);
	CHECK(!waits);

	// codex takes the screen in the middle of its own streamed answer, claude in the middle of a turn
	const auto stream = [](const std::string& event) { return R"({"type":"stream_event","event":)" + event + "}"; };
	lane.apply_line(stream(R"({"type":"message_start","message":{"id":"x2"}})"));
	lane.apply_line(stream(R"({"type":"content_block_start","index":0,"content_block":{"type":"text","text":""}})"));
	lane.apply_line(stream(R"({"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"one "}})"));
	screen.apply_line(R"({"type":"control_request","request_id":"r2","request":{"subtype":"can_use_tool","tool_name":"Bash","input":{"command":"rm"},"tool_use_id":"t2"}})");
	mirror.sync(lane, screen, "codex", "k#codex", "Codex");
	const size_t shown = screen.size();
	lane.adopt(screen, "claude", "k#claude");
	CHECK(lane.size() == shown);
	size_t own = 0, users = 0;
	bool forwarded = false;
	for (size_t i = 0; i < lane.size(); ++i) {
		const Block& b = lane.blocks()[i];
		CHECK(b.uid == screen.blocks()[i].uid); // the same conversation, in the same order
		if (b.kind == Block::Kind::User) ++users;
		else if (b.lane.empty()) ++own;
		if (b.kind == Block::Kind::Approval && b.origin.engine == "claude") forwarded = b.forward_key == "k#claude" && b.forward_id == "r2" && b.lane == "claude";
	}
	CHECK(users == 1 && own == 3 && forwarded);
	lane.apply_line(stream(R"({"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"two"}})"));
	bool grown = false;
	for (const Block& b : lane.blocks()) grown = grown || b.text == "one two";
	CHECK(grown);
	// claude goes on where it was, now mirrored the other way: only what is new
	session::LaneMirror back;
	back.known(screen);
	CHECK(!back.sync(screen, lane, "claude", "k#claude", "Claude"));
	screen.apply_line(R"({"type":"assistant","message":{"id":"m9","role":"assistant","content":[{"type":"text","text":"claude goes on"}]}})");
	CHECK(back.sync(screen, lane, "claude", "k#claude", "Claude") && lane.size() == shown + 1);
}

Block of(Block b, const std::string& fanout) {
	b.fanout = fanout;
	return b;
}
Block pick(const std::string& fanout, const std::string& engine) {
	Conversation c;
	c.add_pick(fanout, engine);
	return c.blocks().front();
}

// one message to several engines: its answers found, wherever they landed; the one the user chose
void test_fanouts() {
	std::vector<Block> blocks = {
		user("before", { "claude" }), says("claude", "hello"),
		of(user("which db?", { "claude", "codex", "agy" }), "f1"),
		of(says("codex", "postgres"), "f1"), of(edits("claude", "a.sql", "Edit a.sql"), "f1"),
		user("next", { "claude" }), says("claude", "not of it"),
		of(says("claude", "sqlite", "opus"), "f1"), // late: still an answer to the first message
	};
	Block died = of(says("agy", "no quota"), "f1");
	died.kind = Block::Kind::Error;
	blocks.push_back(died);
	auto all = session::fanouts_of(blocks);
	CHECK(all.size() == 1);
	CHECK(all[0].id == "f1" && all[0].ask == 2 && all[0].lanes.size() == 3 && all[0].picked.empty() && all[0].can_pick());
	CHECK(all[0].lanes[0].engine == "claude" && all[0].lanes[0].blocks == (std::vector<size_t>{ 4, 7 }) && all[0].lanes[0].answer == 7 && all[0].lanes[0].model == "opus");
	CHECK(all[0].lanes[1].engine == "codex" && all[0].lanes[1].answer == 3 && !all[0].lanes[1].failed);
	CHECK(all[0].lanes[2].failed && all[0].lanes[2].answer == session::Fanout::kNone);
	// the last choice counts; "" keeps them all
	blocks.push_back(pick("f1", "claude"));
	blocks.push_back(pick("f1", "codex"));
	CHECK(session::fanouts_of(blocks)[0].picked == "codex" && session::picked_engine(blocks, "f1") == "codex");
	CHECK(!session::last_pick(blocks, blocks.size() - 2) && session::last_pick(blocks, blocks.size() - 1));
	blocks.push_back(pick("f1", ""));
	CHECK(session::fanouts_of(blocks)[0].picked.empty());
	// nobody answered yet, one engine only, its message not in the part shown
	CHECK(!session::fanouts_of({ of(user("x", { "claude", "codex" }), "f2") })[0].can_pick());
	CHECK(!session::fanouts_of({ of(user("x", { "codex" }), "f3"), of(says("codex", "y"), "f3") })[0].can_pick());
	all = session::fanouts_of({ of(says("codex", "y"), "f4") });
	CHECK(all.size() == 1 && all[0].ask == session::Fanout::kNone && all[0].lanes.size() == 1);

	// one engine's turn and steps, the other's in between left out
	Block done;
	done.kind = Block::Kind::Result;
	done.text = "Done";
	const std::vector<Block> mixed = { edits("a", "1", "one"), edits("b", "2", "two"), edits("a", "3", "three"), says("b", "b says"), says("a", "a says"), done };
	const auto turns = session::turns_of(mixed, { 0, 2, 4, 5 });
	CHECK(turns.size() == 1 && turns[0].first == 0 && turns[0].end == 6 && turns[0].answer == 4 && turns[0].result == 5 && turns[0].steps == 2);
	const auto groups = session::group_tools(mixed, { 0, 2, 4, 5 });
	CHECK(groups.size() == 1 && groups[0].first == 0 && groups[0].end == 3 && groups[0].steps == 2);
	CHECK(session::group_tools(mixed, { 1, 3 }).empty() && session::turns_of(mixed, {}).empty());
}

// the choice kept in the history, and told to each engine once
void test_pick() {
	const Block p = pick("f1", "codex");
	const std::string line = session::history_line(p);
	const auto back = session::parse_history_line(line);
	CHECK(back && back->kind == Block::Kind::Pick && back->fanout == "f1" && back->to == std::vector<std::string>{ "codex" });
	CHECK(session::history_kept(p));
	CHECK(session::parse_history("{\"k\":\"later kind\"}\n" + line + "\n").size() == 1); // an unknown line is left out, not an error

	session::DeltaOptions options;
	options.name = named;
	std::vector<Block> blocks = { of(user("which db?", { "claude", "codex" }), "f1"), of(says("claude", "sqlite"), "f1"), of(says("codex", "postgres"), "f1"), p };
	// both had read the answers already: the choice alone is news
	auto d = session::delta_handoff(blocks, 3, "claude", options);
	CHECK(has(d.text, "The user chose Codex's answer to \"which db?\"") && !has(d.text, "postgres") && d.next == 4);
	d = session::delta_handoff(blocks, 3, "codex", options);
	CHECK(has(d.text, "The user chose your answer"));
	CHECK(session::delta_handoff(blocks, 4, "claude", options).text.empty()); // told once
	// changed before anything was sent: the last word only
	blocks.push_back(pick("f1", "claude"));
	d = session::delta_handoff(blocks, 3, "codex", options);
	CHECK(has(d.text, "chose Claude Code's answer") && !has(d.text, "your answer"));
	// taken back: said only to an engine that knew of it
	blocks.push_back(pick("f1", ""));
	CHECK(session::delta_handoff(blocks, 3, "codex", options).text.empty());
	CHECK(has(session::delta_handoff(blocks, 5, "codex", options).text, "kept every engine's answer"));
	CHECK(session::kept_count(blocks, blocks.size()) == 6);

	// an engine that joins later reads it in the conversation
	session::HandoffInfo info;
	info.name = named;
	blocks.resize(4);
	CHECK(has(session::handoff_transcript(blocks, info), "I chose Codex's answer"));
	blocks[1].text = "sqlite, for sure"; // said last, not the one chosen
	std::swap(blocks[1], blocks[2]);
	CHECK(has(session::handoff_summary(blocks, info, 4000), "postgres") && !has(session::handoff_summary(blocks, info, 4000), "for sure"));

	// a message an engine sent to the others (session_fanout) is not the user's
	Block asked = of(user("check this", { "claude" }), "f9");
	asked.origin = { Kind::Engine, "codex", {} };
	CHECK(has(session::delta_handoff({ asked }, 0, "agy", options).text, "Codex wrote to Claude Code"));
	CHECK(session::delta_handoff({ asked }, 0, "codex", options).text.empty());
	CHECK(session::fanouts_of({ asked })[0].lanes.size() == 1);
}

void test_mentions() {
	const std::vector<session::EngineRef> engines = { { "claude", "Claude" }, { "codex", "Codex" }, { "agy", "Antigravity" }, { "kiro", "Kiro CLI" } };
	const std::vector<session::BotRef> bots = { { "frontend", "Fixo" }, { "kiro", "Kiro" } };
	const std::vector<std::string> all = { "claude", "codex" };
	using List = std::vector<std::string>;
	auto parse = [&](const std::string& text) { return session::engine_mentions(text, engines, bots, all); };
	CHECK(parse("@codex fix it").engines == List{ "codex" } && parse("@codex fix it").text == "fix it");
	CHECK(parse("@Codex: fix it").text == "fix it");
	CHECK((parse("@codex, @claude and @antigravity compare\n\nthis").engines == List{ "codex", "claude", "agy" }));
	CHECK(parse("@codex, @claude and @antigravity compare\n\nthis").text == "compare\n\nthis");
	CHECK(parse("@codex @codex x").engines.size() == 1);
	CHECK(parse("@codex and then stop").text == "and then stop");
	CHECK((parse("@all which one?").engines == all));
	CHECK(parse("@codex").engines.size() == 1 && parse("@codex").text.empty());
	// not at the start, a file, an unknown name, a bot
	for (const char* text : { "ask @codex", "@codex/readme.md is wrong", "@codexx hi", "@frontend fix it", "@codex! x", "", "@" }) {
		CHECK(parse(text).engines.empty() && parse(text).text == text);
	}
	// a file after them stays in the message
	CHECK(parse("@codex @src/main.cpp is wrong").text == "@src/main.cpp is wrong");
	// a bot of the same name wins, and the caller can say so
	CHECK(parse("@kiro do it").engines.empty() && parse("@kiro do it").shadowed == "kiro" && parse("@kiro do it").bot.empty());
	CHECK(parse("@codex @frontend do it").bot == "frontend");
}

void test_refusals() {
	session::FanoutAsk ask{ "claude", "", 0, { "codex" }, {}, "which one?" };
	CHECK(session::fanout_refusal(ask).empty());
	ask.answering = "f1"; // its own turn came from a fan-out
	CHECK(has(session::fanout_refusal(ask), "cannot start another one"));
	ask.answering.clear();
	ask.text = " \n";
	CHECK(!session::fanout_refusal(ask).empty());
	ask.text = "x";
	ask.unknown = { "gemini" };
	CHECK(has(session::fanout_refusal(ask), "gemini"));
	ask.unknown.clear();
	ask.targets.clear();
	CHECK(has(session::fanout_refusal(ask), "Nobody to ask"));
	ask.targets = { "codex" };
	ask.asked = session::kMaxAsksPerTurn;
	CHECK(has(session::fanout_refusal(ask), "5 times"));
}

} // namespace

int lane_tests(int& checks) {
	test_origin_lines();
	test_record();
	test_delta();
	test_mirror();
	test_fanouts();
	test_pick();
	test_mentions();
	test_refusals();
	checks += g_checks;
	return g_failures;
}
