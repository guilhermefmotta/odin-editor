// The one activity model (src/activity/activity_model): the states by priority (needs you > error >
// stuck > working > queued > done-unread > idle), the store's incremental updates (a revision only on
// a real change, one notify per batch), per-workspace / per-session queries and counts, the order of
// the Activity modal, finished / seen kept across restarts (SeenStore), the pill's text.
#include "activity/activity_model.hpp"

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

Item item(const std::string& id, State state, const std::string& ws, int64_t since = 0, bool open = true) {
	Item i;
	i.id = id;
	i.session = id;
	i.state = state;
	i.workspace_id = ws;
	i.since = since;
	i.open = open;
	i.title = id;
	return i;
}

void test_derive() {
	Need need = Need::None;
	CHECK(derive({}, &need) == State::Idle && need == Need::None);
	Signals s;
	s.busy = true;
	CHECK(derive(s) == State::Working);
	// a prompt wins over working (the audit: a waiting session was counted as working too)
	s.prompts = 1;
	CHECK(derive(s, &need) == State::NeedsYou && need == Need::Permission);
	s.question = true;
	CHECK(derive(s, &need) == State::NeedsYou && need == Need::Question);
	// needs you > error > stuck > working
	Signals e;
	e.failed = true;
	e.stuck = true;
	e.busy = true;
	CHECK(derive(e) == State::Error);
	e.failed = false;
	CHECK(derive(e) == State::Stuck);
	e.asks = 1;
	CHECK(derive(e, &need) == State::NeedsYou && need == Need::McpAsk);
	e.deferred = true;
	CHECK(derive(e, &need) == State::NeedsYou && need == Need::Deferred);
	// a usage limit: needs you when it does not resume by itself, queued when it does
	Signals p;
	p.paused = true;
	CHECK(derive(p, &need) == State::NeedsYou && need == Need::Limit);
	p.auto_resume = true;
	CHECK(derive(p) == State::Queued);
	// set_status waiting: only while no turn runs
	Signals w;
	w.status_waiting = true;
	CHECK(derive(w, &need) == State::NeedsYou && need == Need::Status);
	w.busy = true;
	CHECK(derive(w) == State::Working);
	// queued > done-unread > idle
	Signals q;
	q.queued = true;
	q.unread = true;
	CHECK(derive(q) == State::Queued);
	q.queued = false;
	CHECK(derive(q) == State::DoneUnread);
}

void test_keys() {
	for (State s : { State::NeedsYou, State::Error, State::Stuck, State::Working, State::Queued, State::DoneUnread, State::Idle })
		CHECK(state_from(state_key(s)) == s);
	CHECK(!state_from("nope"));
	CHECK(std::string(kind_key(Kind::DirectRun)) == "direct");
	CHECK(std::string(kind_key(Kind::Conflict)) == "conflict");
	CHECK(std::string(need_key(Need::Conflict)) == "conflict");
	CHECK(std::string(need_key(Need::Limit)) == "limit");
	CHECK(elapsed(5) == "5s" && elapsed(125) == "2m" && elapsed(7300) == "2h" && elapsed(200000) == "2d" && elapsed(-3) == "0s");
}

void test_model() {
	Model m;
	int told = 0;
	const int id = m.subscribe([&] { ++told; });
	CHECK(m.upsert(item("a", State::Working, "w1", 100)));
	CHECK(m.upsert(item("b", State::NeedsYou, "w2", 200)));
	CHECK(m.upsert(item("c", State::DoneUnread, "w1", 50)));
	const uint64_t rev = m.revision();
	// the same item again: nothing changed, no revision, no notify
	CHECK(!m.upsert(item("a", State::Working, "w1", 100)));
	CHECK(m.revision() == rev);
	// one notify per batch
	CHECK(m.notify());
	CHECK(told == 1);
	CHECK(!m.notify());
	CHECK(told == 1);
	// the order: needs you first, then working, then done
	auto all = m.sorted();
	CHECK(all.size() == 3 && all[0]->id == "b" && all[1]->id == "a" && all[2]->id == "c");
	// per workspace, per session
	auto w1 = m.of_workspace("w1");
	CHECK(w1.size() == 2 && w1[0]->id == "a");
	CHECK(m.of_session("b") && m.of_session("b")->workspace_id == "w2");
	CHECK(!m.of_session("zzz"));
	// counts agree with the items (every surface reads these)
	Counts c = m.counts();
	CHECK(c.needs_you == 1 && c.working == 1 && c.unread == 1 && c.open == 3 && c.total() == 3);
	Counts c1 = m.counts("w1");
	CHECK(c1.working == 1 && c1.unread == 1 && c1.needs_you == 0);
	auto by = m.counts_by_workspace();
	CHECK(by.size() == 2 && by["w1"].working == 1 && by["w2"].needs_you == 1);
	// a state change moves it
	Item a = *m.find("a");
	a.state = State::Stuck;
	CHECK(m.upsert(a));
	CHECK(m.counts().stuck == 1 && m.counts().working == 0);
	CHECK(m.notify() && told == 2);
	// a source's whole list: what it no longer has goes
	CHECK(m.upsert(item("queued:x:1", State::Queued, "w1", 0, false)));
	CHECK(m.upsert(item("queued:x:2", State::Queued, "w1", 0, false)));
	CHECK(m.retain("queued:", { "queued:x:2" }) == 1);
	CHECK(!m.find("queued:x:1") && m.find("queued:x:2"));
	CHECK(m.counts().queued == 1 && m.counts().open == 3);
	CHECK(m.remove("queued:x:2") && !m.remove("queued:x:2"));
	m.unsubscribe(id);
	m.upsert(item("d", State::Idle, "w1"));
	m.notify();
	CHECK(told == 2);
}

void test_order() {
	// waiting / working: the oldest first (waited longest), unknown starts last; finished: newest first
	Item x = item("x", State::Working, "w", 300), y = item("y", State::Working, "w", 100), z = item("z", State::Working, "w", 0);
	CHECK(before(y, x) && before(x, z) && !before(z, y));
	Item d1 = item("d1", State::DoneUnread, "w"), d2 = item("d2", State::DoneUnread, "w");
	d1.finished_at = 10;
	d2.finished_at = 20;
	CHECK(before(d2, d1));
	CHECK(before(item("n", State::NeedsYou, "w", 999), x));
}

void test_seen() {
	SeenStore s;
	CHECK(!s.unread("k"));
	s.finished("k", 100, false);
	CHECK(s.unread("k") && !s.failed_unread("k") && s.dirty());
	s.seen("k", 105);
	CHECK(!s.unread("k"));
	// a later end: unread again
	s.finished("k", 200, true);
	CHECK(!s.unread("k") && s.failed_unread("k"));
	// a new turn: the old news are old
	s.started("k");
	CHECK(!s.unread("k") && !s.failed_unread("k"));
	s.finished("k", 300, false);
	// across a restart
	const std::string json = s.to_json();
	SeenStore back;
	CHECK(back.from_json(json));
	CHECK(back.unread("k") && back.find("k")->finished_at == 300 && back.find("k")->seen_at == 200);
	CHECK(!back.dirty());
	CHECK(!back.from_json("not json"));
	// pruning: old news and read entries a day old go
	SeenStore p;
	p.finished("old", 1000, false);
	p.finished("read", 1000000, false);
	p.seen("read", 1000000);
	p.finished("new", 1000000 + 90000, false);
	CHECK(p.prune(1000000 + 100000, 7 * 24 * 3600) == 2);
	CHECK(p.find("new") && !p.find("old") && !p.find("read"));
	p.forget("new");
	CHECK(!p.find("new"));
}

void test_pill() {
	CHECK(pill_text({}).empty());
	Counts c;
	c.needs_you = 2;
	c.working = 3;
	c.unread = 1;
	c.stuck = 1;
	c.error = 1;
	CHECK(pill_text(c) == "\xE2\x97\x86 2  \xE2\x97\x8F 3  \xE2\x9C\x93 1  ! 2");
	Counts w;
	w.working = 1;
	CHECK(pill_text(w) == "\xE2\x97\x8F 1");
	Item i = item("s", State::NeedsYou, "w1");
	i.kind = Kind::DirectRun;
	i.need = Need::Permission;
	i.bot_name = "Fixo";
	i.workspace_name = "Workspace 1";
	i.engine = "codex";
	i.model = "astra";
	const std::string d = describe(i);
	CHECK(d.find("needs-you direct Fixo") == 0);
	CHECK(d.find("[permission]") != std::string::npos && d.find("[codex/astra]") != std::string::npos);
}

} // namespace

int main() {
	test_derive();
	test_keys();
	test_model();
	test_order();
	test_seen();
	test_pill();
	std::printf("%d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
