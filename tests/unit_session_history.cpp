// The conversation the editor keeps of every session, whatever the engine (session/session_history):
// blocks written as lines and read back, a turn at work left for the next write, the file appended and
// read whole, an engine's transcript imported, and the seed a new engine session gets to continue a
// reopened one: on the same engine (its resume unavailable) and on ANOTHER engine than it started on.
#include "session/agent_protocol.hpp"
#include "session/fork.hpp"
#include "session/handoff.hpp"
#include "session/session_history.hpp"
#include "session/session_model.hpp"
#include "session/view_state.hpp"
#include "core/files.hpp"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <format>
#include <string>
#include <system_error>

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

bool has(const std::string& text, const std::string& piece) { return text.find(piece) != std::string::npos; }

// a Claude Code conversation as its stream / transcript says it: a request, a tool call and its result, an answer
Conversation claude_conversation() {
	Conversation c;
	c.apply_line(R"({"type":"user","message":{"role":"user","content":"Add a depth limit to the parser"},"timestamp":"2026-12-01T10:00:00Z"})");
	c.apply_line(R"({"type":"assistant","message":{"id":"m1","role":"assistant","content":[{"type":"thinking","thinking":"secret reasoning"}]}})");
	c.apply_line(R"({"type":"assistant","message":{"id":"m2","role":"assistant","content":[{"type":"tool_use","id":"t1","name":"Edit","input":{"file_path":"src/parse.cpp","old_string":"a","new_string":"b"}}]}})");
	c.apply_line(R"({"type":"user","message":{"role":"user","content":[{"type":"tool_result","tool_use_id":"t1","content":"The file was updated.","is_error":false}]}})");
	c.apply_line(R"({"type":"assistant","message":{"id":"m3","role":"assistant","content":[{"type":"text","text":"Done: parse_expr stops at depth 256."}]}})");
	c.settle();
	return c;
}

void test_lines() {
	Block user;
	user.kind = Block::Kind::User;
	user.text = "line one\nline \"two\"";
	user.when = 1765960000;
	auto back = session::parse_history_line(session::history_line(user));
	CHECK(back && back->kind == Block::Kind::User && back->text == user.text && back->when == 1765960000);

	Block tool;
	tool.kind = Block::Kind::Tool;
	tool.tool_name = "Bash";
	tool.tool_arg = "go test ./...";
	tool.label = "Run the tests";
	tool.result = std::string(5000, 'x');
	tool.state = Block::State::Failed;
	const std::string line = session::history_line(tool, 100);
	CHECK(line.find('\n') == std::string::npos);
	back = session::parse_history_line(line);
	CHECK(back && back->kind == Block::Kind::Tool && back->tool_name == "Bash" && back->tool_arg == "go test ./..." && back->label == "Run the tests");
	CHECK(back && back->result.size() == 100 && back->state == Block::State::Failed);

	{
		// how long a step took is kept
		session::Block step;
		step.kind = session::Block::Kind::Tool;
		step.tool_name = "Bash";
		step.seconds = 2.5;
		const auto kept = session::parse_history_line(session::history_line(step));
		CHECK(kept && kept->seconds == 2.5);
	}
	CHECK(!session::parse_history_line(""));
	CHECK(!session::parse_history_line("not json"));
	CHECK(!session::parse_history_line(R"({"k":"approval","t":"x"})")); // never kept
	CHECK(session::parse_history("{\"k\":\"user\",\"t\":\"a\"}\r\ngarbage\n{\"k\":\"text\",\"t\":\"b\"}").size() == 2);

	// thinking, prompts and notices are not kept; a blank answer neither
	Block b;
	b.kind = Block::Kind::Thinking;
	b.text = "hmm";
	CHECK(!session::history_kept(b));
	b.kind = Block::Kind::Notice;
	CHECK(!session::history_kept(b));
	b.kind = Block::Kind::Text;
	b.text = "  \n";
	CHECK(!session::history_kept(b));
}

void test_chunks() {
	Conversation c = claude_conversation();
	size_t next = 0;
	std::string chunk = session::history_chunk(c.blocks(), 0, next);
	CHECK(next == c.size());
	const std::vector<Block> read = session::parse_history(chunk);
	CHECK(read.size() == 3); // the request, the Edit, the answer (no thinking)
	CHECK(read.size() == 3 && read[0].kind == Block::Kind::User && read[1].tool_name == "Edit" && read[2].kind == Block::Kind::Text);
	CHECK(!has(chunk, "secret reasoning"));
	// nothing new: nothing written
	CHECK(session::history_chunk(c.blocks(), next, next).empty() && next == c.size());

	// a turn at work: its running step and what follows wait for the next write
	c.add_user("Now run the tests");
	c.apply_line(R"({"type":"assistant","message":{"id":"m4","role":"assistant","content":[{"type":"tool_use","id":"t2","name":"Bash","input":{"command":"go test"}}]}})");
	size_t from = next;
	chunk = session::history_chunk(c.blocks(), from, next);
	CHECK(has(chunk, "Now run the tests") && !has(chunk, "go test"));
	CHECK(next == c.size() - 1);
	c.apply_line(R"({"type":"user","message":{"role":"user","content":[{"type":"tool_result","tool_use_id":"t2","content":"ok","is_error":false}]}})");
	from = next;
	chunk = session::history_chunk(c.blocks(), from, next);
	CHECK(has(chunk, "go test") && next == c.size());
}

void test_file() {
	const fs::path dir = fs::temp_directory_path() / "odin-history-test";
	std::error_code error;
	fs::remove_all(dir, error);
	const fs::path file = session::history_file(dir, "h-abc/../x y");
	CHECK(file.parent_path() == dir / "session-history");
	CHECK(file.filename().string() == "h-abc_.._x_y.jsonl");

	// written as it settles (appended), read whole when the session opens
	Conversation c = claude_conversation();
	size_t next = 0;
	CHECK(session::append_history(file, session::history_chunk(c.blocks(), 0, next)));
	c.add_user("second request");
	size_t more = next;
	CHECK(session::append_history(file, session::history_chunk(c.blocks(), next, more)));
	std::string text;
	CHECK(files::read(file, text));
	std::vector<Block> blocks = session::parse_history(text);
	CHECK(blocks.size() == 4 && blocks.back().text == "second request");

	// a conversation read back: the chat's blocks, settled, its first prompt known
	Conversation restored;
	restored.restore(blocks);
	CHECK(restored.size() == 4 && restored.first_prompt() == "Add a depth limit to the parser");
	for (const Block& b : restored.blocks()) CHECK(b.state != Block::State::Running);

	// replaced whole (an engine's transcript imported, a conversation made shorter)
	CHECK(session::write_history(file, claude_conversation().blocks()));
	CHECK(files::read(file, text) && session::parse_history(text).size() == 3);
	fs::remove_all(dir, error);
}

void test_seed() {
	// nothing said before the message being sent: nothing to seed (a new session)
	Conversation fresh;
	fresh.add_user("hello");
	session::HandoffInfo info;
	info.from_engine = info.to_engine = "Claude Code";
	CHECK(session::seed_blocks(fresh.blocks()).empty());
	CHECK(session::seed_handoff(fresh.blocks(), info, "/tmp/h.md").empty());
	CHECK(session::seed_handoff({}, info, "/tmp/h.md").empty());

	// the same engine, its resume unavailable (the transcript is gone): the conversation kept by the editor
	Conversation c = claude_conversation();
	c.add_notice("Saved session · your next message continues it");
	c.add_user("Now add a test"); // the message being sent
	const std::vector<Block> past = session::seed_blocks(c.blocks());
	CHECK(past.size() == 3); // request, Edit, answer: no thinking, no notice, not the message being sent
	std::string seed = session::seed_handoff(c.blocks(), info, "/tmp/h.md");
	CHECK(has(seed, "new Claude Code session"));
	CHECK(has(seed, "Add a depth limit to the parser") && has(seed, "parse_expr stops at depth 256") && has(seed, "src/parse.cpp"));
	CHECK(!has(seed, "Now add a test") && !has(seed, "Saved session") && !has(seed, "secret reasoning"));

	// (3) ANOTHER engine than it started on: the Claude Code conversation, persisted, read back, continues on Codex
	const fs::path dir = fs::temp_directory_path() / "odin-history-seed-test";
	std::error_code error;
	fs::remove_all(dir, error);
	const fs::path file = session::history_file(dir, "1765960000-1");
	CHECK(session::write_history(file, claude_conversation().blocks()));
	std::string text;
	CHECK(files::read(file, text));
	Conversation reopened;
	reopened.restore(session::parse_history(text));
	reopened.add_user("Continue with the tests");
	session::HandoffInfo other;
	other.from_engine = "Claude Code";
	other.to_engine = "Codex";
	seed = session::seed_handoff(reopened.blocks(), other, (dir / "h.md").string());
	CHECK(has(seed, "continues on Codex") && has(seed, "ran on Claude Code"));
	CHECK(has(seed, "Add a depth limit to the parser") && has(seed, "parse_expr stops at depth 256"));
	CHECK(!has(seed, "Continue with the tests"));
	// as AgentSession sends it: wrapped, hidden again when a transcript is read back
	const std::string wrapped = session::handoff_wrap(other.from_engine, (dir / "h.md").string(), seed) + "\n\nContinue with the tests";
	const auto unwrapped = session::handoff_unwrap(wrapped);
	CHECK(unwrapped && unwrapped->rest == "Continue with the tests" && unwrapped->from == "Claude Code");

	// a long conversation: the file is referenced, a summary and the latest part go inline, within budget
	Conversation big;
	for (int i = 0; i < 200; ++i) {
		big.add_user("request " + std::to_string(i) + " " + std::string(400, 'r'));
		big.apply_line(R"({"type":"assistant","message":{"id":"a)" + std::to_string(i) + R"(","role":"assistant","content":[{"type":"text","text":"answer )" +
			std::to_string(i) + " " + std::string(400, 'a') + R"("}]}})");
	}
	big.add_user("the next one");
	seed = session::seed_handoff(big.blocks(), other, "/tmp/whole.md", 20000);
	CHECK(has(seed, "/tmp/whole.md") && has(seed, "answer 199") && !has(seed, "the next one"));
	CHECK(seed.size() < 20000 + 6000);
	fs::remove_all(dir, error);
}

// a Claude Code transcript line of each kind (what `claude --resume` in a terminal appends)
std::string claude_user(const std::string& text) {
	return R"({"type":"user","message":{"role":"user","content":")" + text + R"("},"sessionId":"s1","cwd":"C:\\dev\\pro-ia"})" "\n";
}
std::string claude_answer(const std::string& id, const std::string& text) {
	return R"({"type":"assistant","message":{"id":")" + id + R"(","role":"assistant","content":[{"type":"text","text":")" + text + R"("}]},"sessionId":"s1"})" "\n";
}

void test_outside_turns() {
	auto user = [](const std::string& t) {
		Block b;
		b.kind = Block::Kind::User;
		b.text = t;
		return b;
	};
	auto text = [](const std::string& t) {
		Block b;
		b.kind = Block::Kind::Text;
		b.text = t;
		return b;
	};
	const std::vector<Block> kept = { user("a"), text("A"), user("b"), text("B") };
	// the engine has what the copy has, then more: only the more
	std::vector<Block> engine = { user("a"), text("A"), user("b"), text("B"), user("c"), text("C") };
	std::vector<Block> added = session::outside_turns(kept, engine);
	CHECK(added.size() == 2 && added[0].text == "c" && added[1].text == "C");
	// nothing more: nothing
	CHECK(session::outside_turns(kept, { user("a"), text("A"), user("b"), text("B2") }).empty());
	// the engine's first message carries what Odin put before it (a handoff, instructions)
	engine = { user("<instructions>x</instructions>\n\nb"), text("B"), user("c"), text("C") };
	CHECK(session::outside_turns(kept, engine).size() == 2);
	// another engine's history (no message of the copy): none
	CHECK(session::outside_turns(kept, { user("x"), text("X"), user("y") }).empty());
	CHECK(session::outside_turns({}, engine).empty());
	// the same message twice: the one whose earlier messages agree, so the later "continue" is new
	const std::vector<Block> again = { user("fix it"), text("1"), user("continue"), text("2") };
	engine = { user("fix it"), text("1"), user("continue"), text("2"), user("continue"), text("3") };
	added = session::outside_turns(again, engine);
	CHECK(added.size() == 2 && added[1].text == "3");
}

// an ACP session cut by a crash: the copy has its last turn's first steps, the editor's live transcript all
void test_unsaved_tail() {
	auto block = [](Block::Kind kind, const std::string& t) {
		Block b;
		b.kind = kind;
		b.text = t;
		return b;
	};
	using K = Block::Kind;
	const std::vector<Block> kept = { block(K::User, "a"), block(K::Text, "A"), block(K::User, "fix it"), block(K::Tool, "") };
	// the live transcript: the same turn went on (a step, an answer) after the copy's last write
	std::vector<Block> live = { block(K::User, "a"), block(K::Text, "A"), block(K::User, "fix it"), block(K::Tool, ""), block(K::Tool, ""),
		block(K::Text, "Fixed.") };
	std::vector<Block> tail = session::unsaved_tail(kept, live);
	CHECK(tail.size() == 2 && tail[0].kind == K::Tool && tail[1].text == "Fixed.");
	// and a turn after it (outside_turns alone would have lost the end of "fix it")
	live.push_back(block(K::User, "now test"));
	live.push_back(block(K::Text, "Tested."));
	tail = session::unsaved_tail(kept, live);
	CHECK(tail.size() == 4 && tail[1].text == "Fixed." && tail[2].text == "now test" && tail[3].text == "Tested.");
	CHECK(session::outside_turns(kept, live).size() == 2);
	// nothing more: nothing (opened again after a clean end)
	CHECK(session::unsaved_tail(kept, std::vector<Block>(live.begin(), live.begin() + 4)).empty());
	// the copy's turn does not agree with the transcript's steps: only the turns after it
	const std::vector<Block> other = { block(K::User, "a"), block(K::Text, "A"), block(K::User, "fix it"), block(K::Text, "x") };
	tail = session::unsaved_tail(other, live);
	CHECK(tail.size() == 2 && tail[0].text == "now test");
	// the copy has more of the turn than the transcript (it was written last): nothing
	CHECK(session::unsaved_tail(live, std::vector<Block>(live.begin(), live.begin() + 5)).empty());
	// another session's transcript, an empty copy: nothing
	CHECK(session::unsaved_tail(kept, { block(K::User, "x"), block(K::Text, "X") }).empty());
	CHECK(session::unsaved_tail({}, live).empty());
}

// the live transcript of an ACP session as sync_history reads it when the session opens after a crash
void test_sync_live() {
	const fs::path dir = fs::temp_directory_path() / "odin-history-live-test";
	std::error_code error;
	fs::remove_all(dir, error);
	fs::create_directories(dir, error);
	const fs::path history = session::history_file(dir, "1765960000-7");
	const fs::path live = dir / "acp" / "sess-1.jsonl";
	fs::create_directories(live.parent_path(), error);
	const std::string first = claude_user("Fix hello.go") + claude_answer("m1", "Looking at it.");
	CHECK(files::write(live, first + claude_answer("m2", "Done: fixed.")));
	// the copy as the crash left it: the message and the first answer
	const std::vector<Block> kept = session::engine_blocks(first, "", "sess-1", "");
	CHECK(kept.size() == 2 && session::write_history(history, kept));
	const session::EngineSource source{ live, "", "sess-1", "", {}, true };
	size_t imported = 0;
	std::vector<Block> now = session::sync_history(history, kept, source, imported);
	CHECK(imported == 1 && now.size() == 3 && now.back().text == "Done: fixed.");
	std::string text;
	CHECK(files::read(history, text) && session::parse_history(text).size() == 3);
	// opened again: nothing twice
	now = session::sync_history(history, session::parse_history(text), source, imported);
	CHECK(imported == 0 && now.size() == 3);
	fs::remove_all(dir, error);
}

void test_sync() {
	const fs::path dir = fs::temp_directory_path() / "odin-history-sync-test";
	std::error_code error;
	fs::remove_all(dir, error);
	fs::create_directories(dir, error);
	const fs::path history = session::history_file(dir, "1765960000-1");
	const fs::path transcript = dir / "C--dev-pro-ia" / "s1.jsonl";
	fs::create_directories(transcript.parent_path(), error);

	// a session Odin ran: its copy, and Claude Code's transcript of the same turns
	CHECK(files::write(transcript, claude_user("Add a depth limit") + claude_answer("m1", "Done.")));
	std::vector<Block> kept = session::engine_blocks(claude_user("Add a depth limit") + claude_answer("m1", "Done."), "", "s1", "");
	CHECK(kept.size() == 2);
	CHECK(session::write_history(history, kept));
	const session::EngineSource source{ transcript, "", "s1", "C:/dev/pro-ia", {} };
	size_t imported = 9;
	std::vector<Block> now = session::sync_history(history, kept, source, imported);
	CHECK(imported == 0 && now.size() == 2);
	CHECK(fs::exists(session::sync_file(history)));
	CHECK(session::sync_file(history).filename().string() == "1765960000-1.sync.json");

	// continued in a terminal (`claude --resume s1`): two more turns in the transcript
	CHECK(files::append(transcript, claude_user("Now the tests") + claude_answer("m2", "Tests pass.") + claude_user("Push it") + claude_answer("m3", "Pushed.")));
	now = session::sync_history(history, kept, source, imported);
	CHECK(imported == 4 && now.size() == 6 && now[2].text == "Now the tests" && now.back().text == "Pushed.");
	std::string text;
	CHECK(files::read(history, text));
	std::vector<Block> stored = session::parse_history(text);
	CHECK(stored.size() == 6);
	// opened again (and again): nothing twice, whether the file changed or not
	now = session::sync_history(history, stored, source, imported);
	CHECK(imported == 0 && now.size() == 6);
	CHECK(fs::remove(session::sync_file(history), error)); // the mark lost: the file read again, still nothing twice
	now = session::sync_history(history, stored, source, imported);
	CHECK(imported == 0 && now.size() == 6);
	CHECK(files::read(history, text) && session::parse_history(text).size() == 6);

	// the engine's transcript gone (or never there): the copy unchanged
	const session::EngineSource gone{ dir / "nope.jsonl", "", "s1", "", {} };
	now = session::sync_history(history, stored, gone, imported);
	CHECK(imported == 0 && now.size() == 6);
	now = session::sync_history(history, stored, session::EngineSource{}, imported);
	CHECK(imported == 0 && now.size() == 6);

	// Codex's own rollout (codex in a terminal): its turns past the copy's
	const fs::path rollout = dir / "rollout-2026-12-01T10-00-00-5973b6c0-94b8-487b-a530-2aeb6098ae0e.jsonl";
	const std::string head =
		R"({"timestamp":"2026-12-01T10:00:00Z","type":"session_meta","payload":{"id":"5973b6c0-94b8-487b-a530-2aeb6098ae0e","cwd":"c:\\dev\\pro-ia\\api"}})" "\n"
		R"({"timestamp":"2026-12-01T10:00:01Z","type":"event_msg","payload":{"type":"user_message","message":"Rename the handler"}})" "\n"
		R"({"timestamp":"2026-12-01T10:00:02Z","type":"event_msg","payload":{"type":"agent_message","message":"Renamed."}})" "\n";
	CHECK(files::write(rollout, head));
	std::vector<Block> codex = session::engine_blocks(head, "codex-rollout", "5973b6c0-94b8-487b-a530-2aeb6098ae0e", "c:/dev/pro-ia/api");
	CHECK(codex.size() == 2 && codex[0].kind == Block::Kind::User && codex[0].text == "Rename the handler" && codex[1].text == "Renamed.");
	const fs::path codex_history = session::history_file(dir, "h-5973b6c0");
	CHECK(session::write_history(codex_history, codex));
	const session::EngineSource rollout_source{ rollout, "codex-rollout", "5973b6c0-94b8-487b-a530-2aeb6098ae0e", "c:/dev/pro-ia/api", {} };
	CHECK(files::append(rollout,
		R"({"timestamp":"2026-12-01T11:00:00Z","type":"event_msg","payload":{"type":"user_message","message":"Add a test"}})" "\n"
		R"({"timestamp":"2026-12-01T11:00:02Z","type":"event_msg","payload":{"type":"agent_message","message":"Added."}})" "\n"));
	now = session::sync_history(codex_history, codex, rollout_source, imported);
	CHECK(imported == 2 && now.size() == 4 && now[2].text == "Add a test" && now[3].text == "Added.");
	CHECK(files::read(codex_history, text));
	now = session::sync_history(codex_history, session::parse_history(text), rollout_source, imported);
	CHECK(imported == 0 && now.size() == 4);
	fs::remove_all(dir, error);
}

// two workspaces on one folder: each session's pin is kept in sessions.tsv across a restart; a past
// session pinned to none is not written (found again in the engine's history), its copy is per session
void test_pins_kept() {
	const fs::path dir = fs::temp_directory_path() / "odin-history-pins-test";
	std::error_code error;
	fs::remove_all(dir, error);
	fs::create_directories(dir, error);
	std::vector<session::SessionRecord> records(3);
	records[0].key = "1765960000-1";
	records[0].cwd = records[0].repo = "C:/dev/pro-ia";
	records[0].workspace = "wA-1";
	records[1].key = "1765960001-1";
	records[1].cwd = records[1].repo = "c:\\dev\\pro-ia";
	records[1].workspace = "wB-1";
	records[2].key = "h-old";
	records[2].claude_id = "old";
	records[2].cwd = "C:/dev/pro-ia";
	records[2].history = true; // pinned to none
	session::save_records(dir / "sessions.tsv", records);
	const std::vector<session::SessionRecord> back = session::load_records(dir / "sessions.tsv");
	CHECK(back.size() == 2);
	CHECK(back.size() == 2 && back[0].workspace == "wA-1" && back[1].workspace == "wB-1");
	// the conversation copy is the session's, whatever workspace shows it
	CHECK(session::history_file(dir, records[0].key) != session::history_file(dir, records[1].key));
	fs::remove_all(dir, error);
}

} // namespace

// what is kept on disk: a deleted Odin session's copy goes (an engine's session's copy stays without a
// record); handoffs capped by age and count, never a live record's newest
void test_prune() {
	using ed::session::DiskFile;
	const int64_t now = 10'000'000, day = 24 * 3600;
	const std::vector<DiskFile> hist = {
		{ "1765960000-1.jsonl", now - 3 * day },      // live
		{ "1765960000-2.jsonl", now - 3 * day },      // its record deleted: goes
		{ "1765960000-2.sync.json", now - 3 * day },  // with its mark
		{ "1765960000-3.sync.json", now - 3 * day },  // a mark alone
		{ "1765960000-4.jsonl", now - 60 },           // just written (another window's new session): stays
		{ "h-abc.jsonl", now - 400 * day },           // an engine's session: its copy is its history
		{ "notes.txt", now - 400 * day },
	};
	const auto gone = ed::session::orphan_histories(hist, { "1765960000-1" }, now);
	CHECK(gone == (std::vector<std::string>{ "1765960000-2.jsonl", "1765960000-2.sync.json", "1765960000-3.sync.json" }));
	CHECK(ed::session::history_stem("a-1.sync.json") == "a-1" && ed::session::history_stem("a-1.jsonl") == "a-1" && ed::session::history_stem("x.md").empty());
	CHECK(ed::session::safe_key("a/b c") == "a_b_c");
	// handoffs
	CHECK(ed::session::handoff_owner("1765960000123-1765960000-1-fresh.md") == "1765960000-1");
	CHECK(ed::session::handoff_owner("1765960000123-h-abcdef1234-edited.md") == "h-abcdef1234");
	CHECK(ed::session::handoff_owner("readme.md").empty() && ed::session::handoff_owner("123-x.txt").empty());
	std::vector<DiskFile> hand = {
		{ "1-1765960000-1.md", now - 40 * day },        // a live record's newest: stays however old
		{ "2-1765960000-1.md", now - 50 * day },        // its older one: too old
		{ "3-1765960000-9.md", now - 31 * day },        // no record, too old
		{ "4-1765960000-9-fresh.md", now - 2 * day },   // young: stays
		{ "mine.md", now - 400 * day },                 // not Odin's: never touched
	};
	auto pruned = ed::session::handoffs_to_prune(hand, { "1765960000-1" }, now);
	std::sort(pruned.begin(), pruned.end());
	CHECK(pruned == (std::vector<std::string>{ "2-1765960000-1.md", "3-1765960000-9.md" }));
	// past the newest `keep`: the older ones go (the live newest still stays)
	hand.clear();
	for (int i = 0; i < 10; ++i) hand.push_back({ std::to_string(100 + i) + "-1765960000-9.md", now - 100 + i });
	hand.push_back({ "50-1765960000-1.md", now - 1000 });
	pruned = ed::session::handoffs_to_prune(hand, { "1765960000-1" }, now, 4);
	CHECK(pruned.size() == 6 && std::find(pruned.begin(), pruned.end(), "50-1765960000-1.md") == pruned.end());
	CHECK(std::find(pruned.begin(), pruned.end(), "109-1765960000-9.md") == pruned.end()); // the newest stay
}

// a closed tab's unsent draft and queued messages (session/view_state): kept, given back once, never an empty file
void test_view_state() {
	using ed::session::ViewState;
	ViewState s;
	s.draft = "my unfinished draft\nwith \"quotes\" and ünïcode";
	s.queued = { "then run the tests", "  ", "and commit" };
	const std::optional<ViewState> back = ed::session::parse_view_state(ed::session::view_state_json(s));
	CHECK(back && back->draft == s.draft);
	CHECK(back && back->queued == (std::vector<std::string>{ "then run the tests", "and commit" })); // blank ones dropped
	CHECK(back && ed::session::view_state_composer_text(*back) == s.draft + "\n\nthen run the tests\n\nand commit");
	CHECK(!ed::session::parse_view_state("not json"));
	CHECK(ed::session::parse_view_state("{}") && ed::session::parse_view_state("{}")->empty());
	ViewState queued_only;
	queued_only.queued = { "only queued" };
	CHECK(ed::session::view_state_composer_text(queued_only) == "only queued");
	ViewState blank;
	blank.draft = " \n\t";
	CHECK(blank.empty());
	// the file: <config>/session-view/<key>.json; read once (then gone); empty: no file
	std::error_code ec;
	const fs::path config = fs::temp_directory_path() / "odin-view-state-test";
	fs::remove_all(config, ec);
	const fs::path file = ed::session::view_state_file(config, "1765960000-1");
	CHECK(file == config / "session-view" / "1765960000-1.json");
	CHECK(ed::session::view_state_file(config, "").empty());
	CHECK(ed::session::view_state_file(config, "../x").empty());
	CHECK(ed::session::save_view_state(file, s) && fs::exists(file, ec));
	const std::optional<ViewState> taken = ed::session::take_view_state(file);
	CHECK(taken && taken->draft == s.draft && taken->queued.size() == 2);
	CHECK(!fs::exists(file, ec) && !ed::session::take_view_state(file));
	CHECK(ed::session::save_view_state(file, s) && ed::session::save_view_state(file, ViewState{}) && !fs::exists(file, ec)); // emptied: removed
	fs::remove_all(config, ec);
}

// a message typed while the session works (session/fork): what Enter / the keys do, the fork's context and
// notes, the queue's order (docs/plans/multitasking.md B4)
void test_busy_send() {
	using ed::session::BusySend;
	using ed::session::busy_choice;
	CHECK(ed::session::parse_busy_send("parallel") == BusySend::Parallel);
	CHECK(ed::session::parse_busy_send("\"Steer\"") == BusySend::Steer);
	CHECK(ed::session::parse_busy_send("queue") == BusySend::Queue);
	CHECK(!ed::session::parse_busy_send("later"));
	for (BusySend b : { BusySend::Parallel, BusySend::Steer, BusySend::Queue, BusySend::Interrupt })
		CHECK(ed::session::parse_busy_send(ed::session::busy_send_name(b)) == b);
	// Enter (the setting): parallel by default
	CHECK(busy_choice(BusySend::Parallel, false, false, true, "Claude Code").action == BusySend::Parallel);
	CHECK(busy_choice(BusySend::Parallel, false, false, true, "Claude Code").blocked.empty());
	// Enter while it waits for the user: no fork (it would multiply the waiting); the menu's Run in parallel still forks
	CHECK(!busy_choice(BusySend::Parallel, false, true, true, "Claude Code").blocked.empty());
	CHECK(busy_choice(BusySend::Parallel, true, true, true, "Claude Code").blocked.empty());
	// steer: Claude Code yes; an ACP agent no (chosen: said why; the setting: queued instead)
	CHECK(busy_choice(BusySend::Steer, true, false, true, "Claude Code").action == BusySend::Steer);
	const auto acp = busy_choice(BusySend::Steer, true, false, false, "Codex");
	CHECK(has(acp.blocked, "Codex can't take a message mid-turn"));
	CHECK(busy_choice(BusySend::Steer, false, false, false, "Codex").action == BusySend::Queue);
	CHECK(busy_choice(BusySend::Steer, false, false, false, "Codex").blocked.empty());
	CHECK(busy_choice(BusySend::Queue, false, true, false, "Codex").action == BusySend::Queue);

	// the fork's context: what the chat does now, the files it edits, the conversation (its own turns only)
	Conversation c = claude_conversation();
	c.apply_line(R"({"type":"user","message":{"role":"user","content":"Now refactor the lexer"}})");
	Block to_bot;
	to_bot.kind = Block::Kind::User;
	to_bot.text = "@frontend fix the button";
	to_bot.agent = "frontend";
	c.restore_append(to_bot);
	Block steered;
	steered.kind = Block::Kind::User;
	steered.text = "and keep the old API";
	steered.agent = std::string(ed::session::kSteerMark);
	c.restore_append(steered);
	ed::session::ForkInfo info;
	info.title = "Parser work";
	info.bot = "Maestro";
	info.engine = "Claude Code";
	info.editing = { "/dev/app/src/lexer.cpp" };
	const std::string ctx = ed::session::fork_context(c.blocks(), info);
	CHECK(has(ctx, "parallel run forked from the user's chat with Maestro on Claude Code (\"Parser work\")"));
	CHECK(has(ctx, "What the chat is doing now:\n> Now refactor the lexer"));
	CHECK(has(ctx, "Files the chat is editing right now"));
	CHECK(has(ctx, "/dev/app/src/lexer.cpp"));
	CHECK(has(ctx, "Add a depth limit to the parser"));
	CHECK(has(ctx, "Done: parse_expr stops at depth 256."));
	CHECK(has(ctx, "and keep the old API"));       // a steered message is part of its turn
	CHECK(!has(ctx, "fix the button"));            // a message to a bot is not the chat's
	CHECK(has(ctx, "parse.cpp"));                  // the files it changed
	CHECK(ctx.size() <= 7000);
	// the chat's other parallel runs: a new fork knows what they asked and answered, links never cut
	ed::session::ForkInfo with_runs = info;
	with_runs.siblings.push_back({ "make the doc with 5 tenants", "done",
		std::string(1500, 'z') + " Link: https://claude.ai/artifact/ABC123." });
	with_runs.siblings.push_back({ "find the link", "running", {} });
	const std::string sib = ed::session::fork_context(c.blocks(), with_runs);
	CHECK(has(sib, "other parallel runs"));
	CHECK(has(sib, "Asked: make the doc with 5 tenants (done)"));
	CHECK(has(sib, "https://claude.ai/artifact/ABC123"));
	CHECK(!has(sib, "ABC123."));
	CHECK(has(sib, "Asked: find the link (running)"));
	CHECK((ed::session::text_links("see https://a.example/x, and (https://b.example/y) https://a.example/x") ==
		std::vector<std::string>{ "https://a.example/x", "https://b.example/y" }));
	CHECK(has(ed::session::fork_note("doc", "done", std::string(900, 'q') + " https://claude.ai/artifact/Z9", {}), "https://claude.ai/artifact/Z9"));
	// a long conversation: under the budget, the newest kept
	Conversation big;
	for (int i = 0; i < 60; ++i) {
		big.apply_line(std::format(R"({{"type":"user","message":{{"role":"user","content":"request {} {}"}}}})", i, std::string(400, 'x')));
		big.apply_line(std::format(R"({{"type":"assistant","message":{{"id":"a{}","role":"assistant","content":[{{"type":"text","text":"answer {} {}"}}]}}}})", i, i,
			std::string(600, 'y')));
		big.settle();
	}
	const std::string trimmed = ed::session::fork_context(big.blocks(), info, 3000);
	CHECK(trimmed.size() <= 3000);
	CHECK(has(trimmed, "request 0 "));
	CHECK(has(trimmed, "request 59"));
	CHECK(!has(trimmed, "request 30 "));

	CHECK(ed::session::fork_title("run the tests\nand fix what fails") == "\xE2\x86\xB3 run the tests and fix what fails");
	CHECK(ed::session::fork_title("").starts_with("\xE2\x86\xB3 "));
	CHECK(has(ed::session::fork_note("update the docs", "running", {}, {}), "parallel run"));
	const std::string done = ed::session::fork_note("update the docs", "done", "README updated.", { "/dev/app/README.md", "/dev/app/docs/a.md" });
	CHECK(has(done, "While you worked, a parallel run of this chat did: \"update the docs\""));
	CHECK(has(done, "Files: README.md, a.md."));
	CHECK(has(done, "Result: README.md updated.") || has(done, "Result: README updated."));
	CHECK(has(ed::session::fork_note("x", "failed", {}, {}), "failed"));
	// a sibling's end, told to a fork still at work: its task, its files, its answer and links past any clip
	const std::string news = ed::session::fork_sibling_note("make the doc with 5 tenants", "done", std::string(2000, 'z') + " https://claude.ai/artifact/T5",
		{ "/dev/app/docs/tenants.md" });
	CHECK(has(news, "asked: \"make the doc with 5 tenants\""));
	CHECK(has(news, "just finished."));
	CHECK(has(news, "Files it changed: tenants.md."));
	CHECK(has(news, "https://claude.ai/artifact/T5"));
	CHECK(news.size() < 2000);
	CHECK(has(ed::session::fork_sibling_note("x", "failed", {}, {}), "failed."));
	CHECK(!has(ed::session::fork_sibling_note("x", "stopped", {}, {}), "Its answer"));
	// the chat's files a message names
	const std::vector<std::string> editing = { "/dev/app/src/lexer.cpp", "/dev/app/src/parse.cpp" };
	CHECK((ed::session::fork_overlap("also tidy lexer.cpp please", editing) == std::vector<std::string>{ "/dev/app/src/lexer.cpp" }));
	CHECK((ed::session::fork_overlap("tidy src/parse.cpp:10", editing) == std::vector<std::string>{ "/dev/app/src/parse.cpp" }));
	CHECK(ed::session::fork_overlap("tidy mylexer.cpp", editing).empty());
	const std::string quote = ed::session::fork_quote("Line one\n\nLine two\n", "update the docs");
	CHECK(quote == "> **Parallel run** \xC2\xB7 update the docs\n>\n> Line one\n>\n> Line two\n");

	// the queue: one item moved, clamped
	std::vector<std::string> q = { "a", "b", "c" };
	CHECK((ed::session::queue_move(q, 2, -1) && q == std::vector<std::string>{ "a", "c", "b" }));
	CHECK((ed::session::queue_move(q, 0, 5) && q == std::vector<std::string>{ "c", "b", "a" }));
	CHECK(!ed::session::queue_move(q, 0, -1));
	CHECK(!ed::session::queue_move(q, 7, 1));
	// the queue on disk keeps each message apart (never merged), with no draft
	ed::session::ViewState state;
	state.queued = { "first", "second" };
	const auto back = ed::session::parse_view_state(ed::session::view_state_json(state));
	CHECK(back && back->queued == state.queued && back->draft.empty());
}


int lane_tests(int& checks); // unit_lanes.cpp: its failures

int main() {
	test_busy_send();
	test_view_state();
	test_prune();
	test_pins_kept();
	test_lines();
	test_chunks();
	test_file();
	test_seed();
	test_outside_turns();
	test_unsaved_tail();
	test_sync_live();
	test_sync();
	g_failures += lane_tests(g_checks);
	std::printf("%d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
