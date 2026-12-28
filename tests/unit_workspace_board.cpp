// The Workspace board (src/workspace/workspace_board_model): derived columns, the user's override and
// when it goes stale, the Pinned strip, search over names / folders / branches / bots, older Done cards
// hidden behind "Show older", the order in a column, and the override kept in workspaces.json.
#include "workspace/workspace_board_model.hpp"

#include <cstdio>
#include <string>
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

using namespace ed;
using wsman::Stage;

constexpr int64_t kNow = 1'800'000'000'000LL;
constexpr int64_t kDay = 24LL * 60 * 60 * 1000;

wsman::Row row(const std::string& id, const std::string& name, int64_t used = kNow - 1000) {
	wsman::Row r;
	r.id = id;
	r.name = name;
	r.roots = { "/src/" + name };
	r.used = used;
	return r;
}

wslist::Entry entry(const std::string& id, const std::string& stage = {}, const std::string& from = {}, bool pinned = false) {
	wslist::Entry e;
	e.id = id;
	e.name = id;
	e.stage = stage;
	e.stage_from = from;
	e.pinned = pinned;
	return e;
}

activity::Item bot(const std::string& id, const std::string& ws, const std::string& name, const std::string& title, activity::State state) {
	activity::Item i;
	i.id = id;
	i.session = id;
	i.workspace_id = ws;
	i.bot_name = name;
	i.title = title;
	i.state = state;
	return i;
}

void test_keys() {
	for (Stage s : wsboard::kColumns) CHECK(wsboard::stage_from_key(wsboard::key(s)) == s);
	CHECK(wsboard::stage_from_key("review") == Stage::InReview);
	CHECK(wsboard::stage_from_key("progress") == Stage::InProgress);
	CHECK(wsboard::stage_from_key("In progress") == Stage::InProgress);
	CHECK(wsboard::stage_from_key("DONE") == Stage::Done);
	CHECK(!wsboard::stage_from_key("later"));
	CHECK(!wsboard::stage_from_key(""));
	CHECK(wsboard::column_index(Stage::Todo) == 0 && wsboard::column_index(Stage::Done) == 3);
}

void test_derived() {
	wsman::Row r = row("a", "api");
	CHECK(wsboard::derived(r) == Stage::Todo); // no session yet
	r.sessions = 2;
	CHECK(wsboard::derived(r) == Stage::Done);
	r.changes = 3;
	r.unreviewed = 1;
	CHECK(wsboard::derived(r) == Stage::InReview);
	r.working = 1;
	CHECK(wsboard::derived(r) == Stage::InProgress);
	r.missing = true; // a folder gone: still placed by what it does
	CHECK(wsboard::derived(r) == Stage::InProgress);
	CHECK(wsman::stage_of(r) == Stage::Missing);
}

void test_move_and_place() {
	// dropped on its own derived column: automatic again
	CHECK(wsboard::move(Stage::Done, Stage::Done) == wsboard::Choice{});
	const wsboard::Choice c = wsboard::move(Stage::Done, Stage::Todo);
	CHECK(c.stage == "todo" && c.from == "done");

	// no override: the derived column
	auto p = wsboard::place(Stage::InReview, "", "");
	CHECK(p.column == Stage::InReview && !p.by_user && !p.stale);
	// the user's column while nothing changed
	p = wsboard::place(Stage::Done, "todo", "done");
	CHECK(p.column == Stage::Todo && p.by_user && !p.stale);
	// set to Todo, a bot starts: the derived state wins and the override clears
	p = wsboard::place(Stage::InProgress, "todo", "done");
	CHECK(p.column == Stage::InProgress && !p.by_user && p.stale);
	// set to Todo, changes appear to review (past Todo): cleared
	p = wsboard::place(Stage::InReview, "todo", "done");
	CHECK(p.column == Stage::InReview && p.stale);
	// set to Done while a bot works; it finishes with changes (In review, behind Done): kept
	p = wsboard::place(Stage::InReview, "done", "in-progress");
	CHECK(p.column == Stage::Done && p.by_user && !p.stale);
	// ... then reviewed: Done by itself, nothing to keep
	p = wsboard::place(Stage::Done, "done", "in-progress");
	CHECK(p.column == Stage::Done && !p.by_user && p.stale);
	// set to Done, a bot starts again later: In progress always shows
	p = wsboard::place(Stage::InProgress, "done", "in-review");
	CHECK(p.column == Stage::InProgress && p.stale);
	// set to In review while working (from in-progress): still working, kept
	p = wsboard::place(Stage::InProgress, "in-review", "in-progress");
	CHECK(p.column == Stage::InReview && p.by_user);
	// an unknown key is dropped
	p = wsboard::place(Stage::Done, "someday", "done");
	CHECK(p.column == Stage::Done && p.stale);
	// no "from" (an older file): only the rank decides
	p = wsboard::place(Stage::Done, "todo", "");
	CHECK(p.stale);
	p = wsboard::place(Stage::Todo, "done", "");
	CHECK(p.column == Stage::Done && p.by_user);
}

void test_build() {
	std::vector<wsman::Row> rows;
	wsman::Row a = row("a", "api", kNow - 5 * 60 * 1000);
	a.sessions = 1;
	a.working = 1; // In progress
	wsman::Row b = row("b", "billing", kNow - kDay);
	b.sessions = 1;
	b.changes = 4;
	b.unreviewed = 2; // In review
	wsman::Row c = row("c", "checkout", kNow - 2 * kDay);
	c.sessions = 3; // Done, recent
	wsman::Row d = row("d", "docs", kNow - 40 * kDay);
	d.sessions = 1; // Done, older
	wsman::Row e = row("e", "events", 0); // Todo (no session)
	wsman::Row f = row("f", "frontend", kNow - 3 * kDay);
	f.sessions = 1; // Done, but the user put it in Todo
	wsman::Row g = row("g", "gateway", kNow - 50 * kDay);
	g.sessions = 1; // Done, old, pinned: always shown
	rows = { a, b, c, d, e, f, g };
	wslist::List list;
	list.items = { entry("a"), entry("b"), entry("c"), entry("d"), entry("e"), entry("f", "todo", "done"), entry("g", "", "", true) };
	std::map<std::string, std::vector<activity::Item>> bots;
	bots["a"] = { bot("s2", "a", "Reviewer", "Check the API diff", activity::State::Idle),
		bot("s1", "a", "Builder", "Add rate limiting", activity::State::Working),
		bot("s3", "a", "Scout", "Which endpoint?", activity::State::NeedsYou) };
	bots["b"] = { bot("s4", "b", "Builder", "Invoice export", activity::State::DoneUnread) };

	wsboard::Board board = wsboard::build(rows, list, bots, "", kNow, false);
	CHECK(board.pinned.size() == 1 && board.pinned[0].row.id == "g");
	CHECK(board.columns[0].size() == 2); // e, f (by user)
	CHECK(board.columns[1].size() == 1 && board.columns[1][0].row.id == "a");
	CHECK(board.columns[2].size() == 1 && board.columns[2][0].row.id == "b");
	CHECK(board.columns[3].size() == 1 && board.columns[3][0].row.id == "c");
	CHECK(board.older == 1); // d
	CHECK(board.shown() == 6);
	CHECK(board.stale.empty());
	// in a column, the most recently active first (e was never active)
	CHECK(board.columns[0][0].row.id == "f" && board.columns[0][0].by_user && board.columns[0][0].auto_column == Stage::Done);
	CHECK(board.columns[0][1].row.id == "e" && !board.columns[0][1].by_user);
	// the bots: needs-you first, then working, then idle
	const wsboard::Card* card = board.find("a");
	CHECK(card && card->bots.size() == 3);
	if (card && card->bots.size() == 3) {
		CHECK(card->bots[0].bot_name == "Scout");
		CHECK(card->bots[1].bot_name == "Builder");
		CHECK(card->bots[2].bot_name == "Reviewer");
	}

	// "Show older"
	board = wsboard::build(rows, list, bots, "", kNow, true);
	CHECK(board.older == 0 && board.columns[3].size() == 2);
	// the workspace this window shows is never hidden, and comes first
	rows[3].active = true;
	board = wsboard::build(rows, list, bots, "", kNow, false);
	CHECK(board.older == 0 && board.columns[3].size() == 2 && board.columns[3][0].row.id == "d");
	rows[3].active = false;

	// search: names, folders, bots' titles and names; a query shows older ones too
	board = wsboard::build(rows, list, bots, "rate limit", kNow, false);
	CHECK(board.shown() == 1 && board.find("a"));
	board = wsboard::build(rows, list, bots, "invoice", kNow, false);
	CHECK(board.shown() == 1 && board.find("b"));
	board = wsboard::build(rows, list, bots, "'docs", kNow, false);
	CHECK(board.shown() == 1 && board.find("d") && board.older == 0);
	board = wsboard::build(rows, list, bots, "Scout", kNow, false);
	CHECK(board.shown() == 1 && board.find("a"));
	board = wsboard::build(rows, list, bots, "/src/gate", kNow, false);
	CHECK(board.pinned.size() == 1 && board.shown() == 1);
	board = wsboard::build(rows, list, bots, "nothing-like-this", kNow, false);
	CHECK(board.shown() == 0);

	// the user's Todo goes stale when a bot starts in f
	rows[5].working = 1;
	board = wsboard::build(rows, list, bots, "", kNow, false);
	CHECK(board.stale.size() == 1 && board.stale[0] == "f");
	const wsboard::Card* moved = board.find("f");
	CHECK(moved && moved->column == Stage::InProgress && !moved->by_user);
	// a missing folder keeps its column (and the card says it)
	rows[1].missing = true;
	board = wsboard::build(rows, list, bots, "", kNow, false);
	CHECK(board.find("b") && board.find("b")->column == Stage::InReview && board.find("b")->row.missing);
}

void test_persisted() {
	wslist::List list;
	list.items = { entry("w1", "done", "in-review", true), entry("w2") };
	list.items[0].name = "One";
	list.items[1].name = "Two";
	list.active = "w1";
	const std::string text = wslist::to_json(list).dump();
	const auto back = wslist::parse(text);
	CHECK(back.has_value());
	if (back) {
		CHECK(back->items[0].stage == "done" && back->items[0].stage_from == "in-review" && back->items[0].pinned);
		CHECK(back->items[1].stage.empty() && back->items[1].stage_from.empty() && !back->items[1].pinned);
		CHECK(*back == list);
	}
	// a stage_from without a stage is not kept
	const auto odd = wslist::parse(R"({"version":1,"active":"x","workspaces":[{"id":"x","name":"X","roots":[],"stage_from":"done"}]})");
	CHECK(odd && odd->items[0].stage_from.empty());
	// another window's override merges like any other change
	wslist::List base = list, mine = list, disk = list;
	mine.items[1].stage = "todo";
	mine.items[1].stage_from = "done";
	disk.items[0].pinned = false;
	const wslist::List merged = wslist::merge(base, mine, disk);
	CHECK(merged.items.size() == 2);
	if (merged.items.size() == 2) {
		CHECK(merged.items[0].pinned == false); // theirs
		CHECK(merged.items[1].stage == "todo"); // mine
	}
}

void test_glyphs() {
	CHECK(std::string(wsboard::status_glyph(activity::State::Working)) == "\xE2\x97\x8F");
	CHECK(std::string(wsboard::status_glyph(activity::State::NeedsYou)) == "\xE2\x97\x86");
	CHECK(std::string(wsboard::status_glyph(activity::State::DoneUnread)) == "\xE2\x9C\x93");
	CHECK(std::string(wsboard::status_glyph(activity::State::Stuck)) == "!");
}

} // namespace

int main() {
	test_keys();
	test_derived();
	test_move_and_place();
	test_build();
	test_persisted();
	test_glyphs();
	std::printf("%d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
