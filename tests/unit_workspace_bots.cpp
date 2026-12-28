// The bots under each WORKSPACES row (src/workspace/workspace_bots_model, docs/plans/multitasking.md B5,
// B2e): the rows from the activity model's items (status words, tones, the stop that applies), the idle
// ones behind "+N idle", open by default when shown or needing the user (the user's choice wins), the
// structure that rebuilds the rows, the waiting item a "needs you" row fronts, Mod+Alt+N's cycle.
#include "workspace/workspace_bots_model.hpp"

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

using namespace ed::activity;
using namespace ed::wsbots;

Item item(const std::string& id, State state, const std::string& ws, int64_t since = 0, bool open = true) {
	Item i;
	i.id = id;
	i.session = id;
	i.state = state;
	i.workspace_id = ws;
	i.since = since;
	i.open = open;
	i.title = "task " + id;
	i.bot_id = "maestro";
	i.bot_name = "Maestro";
	i.mascot = "owl";
	i.color = "#7c5cff";
	return i;
}

void test_status() {
	const int64_t now = 1000;
	Item w = item("a", State::Working, "ws", now - 125);
	CHECK(status_of(w, now) == "\xE2\x97\x8F working 2m");
	CHECK(std::string(tone_of(State::Working)) == "t-emerald");
	Item n = item("b", State::NeedsYou, "ws", now - 5);
	n.need = Need::Permission;
	CHECK(status_of(n, now) == "\xE2\x97\x86 permission");
	n.need = Need::McpAsk;
	CHECK(status_of(n, now) == "\xE2\x97\x86 needs you");
	CHECK(std::string(tone_of(State::NeedsYou)) == "t-amber");
	CHECK(status_of(item("c", State::DoneUnread, "ws"), now) == "\xE2\x9C\x93 done");
	CHECK(status_of(item("d", State::Error, "ws"), now) == "! error" && std::string(tone_of(State::Error)) == "t-red");
	CHECK(status_of(item("e", State::Queued, "ws"), now) == "\xE2\x98\xB0 queued");
	CHECK(status_of(item("f", State::Idle, "ws"), now) == "idle" && std::string(tone_of(State::Idle)) == "dim");
	// no start known: no elapsed time
	CHECK(status_of(item("g", State::Working, "ws"), now) == "\xE2\x97\x8F working");
}

void test_stoppable() {
	CHECK(stoppable(item("a", State::Working, "ws")));
	CHECK(stoppable(item("a", State::NeedsYou, "ws")));
	CHECK(!stoppable(item("a", State::DoneUnread, "ws")));
	CHECK(!stoppable(item("a", State::Working, "ws", 0, false))); // its session is not open here
	Item q = item("queued:amsg:7", State::Queued, "ws");
	q.kind = Kind::QueuedTask;
	q.session.clear();
	CHECK(stoppable(q));
	q.id = "queued:flow:3";
	CHECK(!stoppable(q)); // the orchestrator's launches are not cancelled from here
}

void test_block() {
	const int64_t now = 1000;
	Model m;
	m.upsert(item("idle1", State::Idle, "A"));
	m.upsert(item("idle2", State::Idle, "A"));
	m.upsert(item("closed-idle", State::Idle, "A", 0, false)); // history: neither listed nor counted
	m.upsert(item("work", State::Working, "A", 900));
	m.upsert(item("ask", State::NeedsYou, "A", 990));
	m.upsert(item("done", State::DoneUnread, "A", 0, false)); // its tab closed: still listed (unread)
	m.upsert(item("other", State::Working, "B", 900));
	const Block b = block_of(m.of_workspace("A"), now, false);
	CHECK(b.idle == 2);
	CHECK(b.rows.size() == 3);
	CHECK(b.rows.size() == 3 && b.rows[0].id == "ask" && b.rows[1].id == "work" && b.rows[2].id == "done");
	CHECK(b.rows[0].name == "Maestro" && b.rows[0].mascot == "owl" && b.rows[0].title == "task ask");
	CHECK(b.rows[0].stoppable && !b.rows[2].stoppable);
	const Block all = block_of(m.of_workspace("A"), now, true);
	CHECK(all.idle == 0 && all.rows.size() == 5);
	// a title-less item says what it does
	Item s = item("x", State::Working, "C");
	s.title.clear();
	s.snippet = "Bash: make test";
	s.bot_name.clear();
	const Row r = row_of(s, now);
	CHECK(r.title == "Bash: make test" && r.name == "Bot");
	// the structure: the same rows with other texts keep it; a new row changes it
	Model m2 = m;
	Item later = item("work", State::Working, "A", 500);
	later.snippet = "now something else";
	m2.upsert(later);
	CHECK(structure(block_of(m2.of_workspace("A"), now, false)) == structure(b));
	m2.upsert(item("new", State::Working, "A", 950));
	CHECK(structure(block_of(m2.of_workspace("A"), now, false)) != structure(b));
	m2.remove("idle1");
	CHECK(structure(block_of(m.of_workspace("A"), now, false)) != structure(block_of(m2.of_workspace("A"), now, false)));
}

void test_expanded() {
	Counts none, needs;
	needs.needs_you = 1;
	CHECK(expanded(-1, true, none));     // the shown workspace
	CHECK(!expanded(-1, false, none));   // another one, nothing for the user
	CHECK(expanded(-1, false, needs));   // another one that needs the user
	CHECK(!expanded(0, true, needs));    // the user folded it
	CHECK(expanded(1, false, none));     // the user opened it
}

void test_needs_you() {
	Model m;
	m.upsert(item("a1", State::Working, "A", 1));
	m.upsert(item("a2", State::NeedsYou, "A", 5));
	m.upsert(item("a3", State::NeedsYou, "A", 3));
	m.upsert(item("b1", State::NeedsYou, "B", 1));
	m.upsert(item("z1", State::NeedsYou, "Z", 1)); // a workspace not listed
	CHECK(waiting_item(m.of_workspace("A")) == "a3"); // the one waiting longest
	CHECK(waiting_item(m.of_workspace("C")).empty());
	Item noface = item("q", State::NeedsYou, "D");
	noface.session.clear();
	m.upsert(noface);
	CHECK(waiting_item(m.of_workspace("D")).empty()); // nothing to front
	const std::vector<std::string> order = needs_you_order(m, { "B", "A" });
	CHECK((order == std::vector<std::string>{ "b1", "a3", "a2", "z1", "q" }));
	CHECK(next_after(order, m, "") == "b1");
	CHECK(next_after(order, m, "b1") == "a3");
	CHECK(next_after(order, m, "q") == "b1"); // wraps
	CHECK(next_after(order, m, "a1") == "b1"); // not waiting: the first
	CHECK(next_after({}, m, "a1").empty());
}

} // namespace

int main() {
	test_status();
	test_stoppable();
	test_block();
	test_expanded();
	test_needs_you();
	std::printf("%d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
