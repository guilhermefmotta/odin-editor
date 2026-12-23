// Unit tests of session/direct_route: which messages go straight to a bot ("@frontend fix x"), the
// composer's pills, where the @ list offers bots, their ranking, the note the session's model gets.
#include "session/direct_route.hpp"

#include <cstdio>
#include <string>
#include <vector>

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(condition)                                                                       \
	do {                                                                                       \
		++g_checks;                                                                            \
		if (!(condition)) {                                                                    \
			++g_failures;                                                                      \
			std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #condition); \
		}                                                                                      \
	} while (0)

using namespace ed::session;

const std::vector<BotRef> kBots = { { "frontend", "Pixel" }, { "backend", "Forge" }, { "odin:revi", "Revi" } };

void test_parse() {
	// not addressed to a bot: the session's model gets it
	CHECK(!parse_direct("fix the button", kBots));
	CHECK(!parse_direct("ask @frontend to fix the button", kBots)); // a bot named later routes nothing
	CHECK(!parse_direct("@src/app.cpp has a bug", kBots));          // a file mention
	CHECK(!parse_direct("@nobody fix it", kBots));
	CHECK(!parse_direct("me@frontend fix", kBots));
	CHECK(!parse_direct("", kBots));

	auto m = parse_direct("@frontend fix the button bug", kBots);
	CHECK(m && m->bots.size() == 1 && m->bots[0].id == "frontend" && !m->bots[0].fresh);
	CHECK(m && m->tasks[0] == "fix the button bug");

	// blanks first, the name, any case, punctuation after it
	m = parse_direct("  \n@Pixel: fix it\n\nplease ", kBots);
	CHECK(m && m->bots.size() == 1 && m->bots[0].id == "frontend" && m->tasks[0] == "fix it\n\nplease");
	m = parse_direct("@FRONTEND, fix it", kBots);
	CHECK(m && m->bots[0].id == "frontend" && m->tasks[0] == "fix it");

	// "!" starts a fresh session
	m = parse_direct("@frontend! start over", kBots);
	CHECK(m && m->bots[0].fresh && m->tasks[0] == "start over");
	m = parse_direct("@frontend!: start over", kBots);
	CHECK(m && m->bots[0].fresh && m->tasks[0] == "start over");

	// several leading bots: each runs the task; each once ("!" wins)
	m = parse_direct("@frontend @backend @frontend! wire the API", kBots);
	CHECK(m && m->bots.size() == 2 && m->bots[0] == (DirectTarget{ "frontend", true }) && m->bots[1] == (DirectTarget{ "backend", false }));
	CHECK(m && m->tasks.size() == 2 && m->tasks[0] == "wire the API" && m->tasks[1] == "wire the API");
	// a plugin's id with its ':' inside
	m = parse_direct("@odin:revi review it", kBots);
	CHECK(m && m->bots[0].id == "odin:revi" && m->tasks[0] == "review it");
	// the leading run stops at the first word that is not a bot; later mentions stay in the task
	m = parse_direct("@backend @src/api.go is slow, ask @frontend", kBots);
	CHECK(m && m->bots.size() == 1 && m->tasks[0] == "@src/api.go is slow, ask @frontend");
	// no task: still addressed (the composer keeps it, nothing is sent)
	m = parse_direct("@frontend", kBots);
	CHECK(m && m->bots.size() == 1 && m->tasks[0].empty());
	m = parse_direct("@frontend   ", kBots);
	CHECK(m && m->tasks[0].empty());
}

void test_split() {
	const std::vector<BotRef> bots = { { "frontend", "Pixel" }, { "backend", "Forge" } };
	// the user's own sentences
	auto m = parse_direct("@frontend arruma o bot\xC3\xA3o reagrupar que est\xC3\xA1 aparecendo no lugar errado", bots);
	CHECK(m && m->bots.size() == 1 && m->tasks[0] == "arruma o bot\xC3\xA3o reagrupar que est\xC3\xA1 aparecendo no lugar errado");
	m = parse_direct("@frontend faz um infinity scroll no componente X e @backend muda o endpoint Y para aceitar pagina\xC3\xA7\xC3\xA3o", bots);
	CHECK(m && m->bots.size() == 2);
	CHECK(m && m->bots[0].id == "frontend" && m->tasks[0] == "faz um infinity scroll no componente X");
	CHECK(m && m->bots.size() == 2 && m->bots[1].id == "backend" && m->tasks[1] == "muda o endpoint Y para aceitar pagina\xC3\xA7\xC3\xA3o");
	// English, connectors at the edges
	m = parse_direct("@frontend add infinite scroll to the list, and @backend paginate /items too", bots);
	CHECK(m && m->bots.size() == 2 && m->tasks[0] == "add infinite scroll to the list" && m->tasks[1] == "paginate /items");
	m = parse_direct("@frontend fix the header; @backend: add the index", bots);
	CHECK(m && m->bots.size() == 2 && m->tasks[0] == "fix the header" && m->tasks[1] == "add the index");
	m = parse_direct("@frontend fix the header & @backend add the index", bots);
	CHECK(m && m->bots.size() == 2 && m->tasks[0] == "fix the header" && m->tasks[1] == "add the index");
	// a new sentence or line starts a request
	m = parse_direct("@frontend fix the header. @backend add the index", bots);
	CHECK(m && m->bots.size() == 2 && m->tasks[0] == "fix the header." && m->tasks[1] == "add the index");
	m = parse_direct("@frontend fix the header\n@backend add the index", bots);
	CHECK(m && m->bots.size() == 2 && m->tasks[0] == "fix the header" && m->tasks[1] == "add the index");
	// "também" at the edge
	m = parse_direct("@frontend ajusta a lista e @backend tamb\xC3\xA9m muda a API", bots);
	CHECK(m && m->bots.size() == 2 && m->tasks[1] == "muda a API");
	// shared: no text between the mentions ("e" / "and" between them too)
	m = parse_direct("@frontend e @backend revisem o contrato da API", bots);
	CHECK(m && m->bots.size() == 2 && m->tasks[0] == "revisem o contrato da API" && m->tasks[1] == "revisem o contrato da API");
	// a reference inside a request does not split; "\@" never does (and is written plain)
	m = parse_direct("@frontend faz a tela compat\xC3\xADvel com o que o @backend fizer", bots);
	CHECK(m && m->bots.size() == 1 && m->tasks[0] == "faz a tela compat\xC3\xADvel com o que o @backend fizer");
	m = parse_direct("@frontend do the screen and \\@backend reviews it later", bots);
	CHECK(m && m->bots.size() == 1 && m->tasks[0] == "do the screen and @backend reviews it later");
	// a bot named twice: both of its parts
	m = parse_direct("@frontend do X and @backend do Y and @frontend do Z", bots);
	CHECK(m && m->bots.size() == 2 && m->tasks[0] == "do X\n\ndo Z" && m->tasks[1] == "do Y");
	// a last mention with no text: that bot has no task (not sent)
	m = parse_direct("@frontend do X and @backend", bots);
	CHECK(m && m->bots.size() == 2 && m->tasks[0] == "do X" && m->tasks[1].empty());
	// not a direct message when it does not start with a bot
	CHECK(!parse_direct("fix X and @backend do Y", bots));

	CHECK(trim_connectors("  e faz X tamb\xC3\xA9m ,") == "faz X");
	CHECK(trim_connectors("and, do it too") == "do it");
	CHECK(trim_connectors("energia e") == "energia"); // a word starting with "e" stays
	CHECK(trim_connectors("e") == "");

	// the coordination context: the whole message, the others' tasks, not one's own
	m = parse_direct("@frontend faz um infinity scroll no componente X e @backend muda o endpoint Y para aceitar pagina\xC3\xA7\xC3\xA3o", bots);
	const std::string c = coordination_context("@frontend faz um infinity scroll no componente X e @backend muda o endpoint Y para aceitar pagina\xC3\xA7\xC3\xA3o", *m, "frontend");
	CHECK(c.starts_with("Coordinated request:"));
	CHECK(c.find("@backend was asked: muda o endpoint Y para aceitar pagina\xC3\xA7\xC3\xA3o") != std::string::npos);
	CHECK(c.find("@frontend was asked") == std::string::npos);
	CHECK(c.find("The whole message: \"@frontend faz um infinity scroll") != std::string::npos);
	m = parse_direct("@frontend fix it", bots);
	CHECK(coordination_context("@frontend fix it", *m, "frontend").empty());

	// the reviewer of the workflow
	CHECK(review_agent({ { "implement", { "dev" } }, { "Code review", { "revi", "other" } } }) == "revi");
	CHECK(review_agent({ { "Revis\xC3\xA3o", { "revisor" } } }) == "revisor");
	CHECK(review_agent({ { "implement", { "dev" } } }).empty());
}

void test_ranges() {
	auto r = direct_ranges("@frontend @backend! fix @frontend", kBots);
	CHECK(r.size() == 2);
	CHECK(r.size() == 2 && r[0] == std::make_pair(0, 9) && r[1] == std::make_pair(10, 19));
	r = direct_ranges("@frontend: fix", kBots);
	CHECK(r.size() == 1 && r[0] == std::make_pair(0, 9)); // the ':' is not in the pill
	CHECK(direct_ranges("fix @frontend", kBots).empty());

	// where the @ list offers bots: the message's start, or right after its leading bots
	CHECK(leading_position("@", 0, kBots));
	CHECK(leading_position("  @fr", 2, kBots));
	CHECK(leading_position("@frontend @ba", 10, kBots));
	CHECK(leading_position("@frontend @backend", 0, kBots)); // editing the first one
	CHECK(!leading_position("fix @fr", 4, kBots));
	CHECK(!leading_position("@frontend fix @ba", 14, kBots));
	CHECK(leading_position("@frontend fix it and @ba", 21, kBots)); // a later request
	CHECK(!leading_position("@frontend fix it and \\@ba", 22, kBots));
	r = direct_ranges("@frontend do X and @backend do Y", kBots);
	CHECK(r.size() == 2 && r[1] == std::make_pair(19, 27));
}

void test_rank() {
	const std::vector<BotOption> bots = { { "backend", "Forge", "API and database" }, { "frontend", "Pixel", "UI, buttons, CSS" },
		{ "revi", "Revi", "reviewer" } };
	auto r = rank_bots("", bots);
	CHECK(r.size() == 3 && r[0] == 0 && r[1] == 1 && r[2] == 2); // all, in the team's order
	r = rank_bots("front", bots);
	CHECK(!r.empty() && r[0] == 1);
	r = rank_bots("pix", bots); // the name
	CHECK(r.size() == 1 && r[0] == 1);
	r = rank_bots("fe", bots); // fuzzy: f…e in "frontend" (and "Forge")
	CHECK(!r.empty());
	r = rank_bots("database", bots); // the role counts too
	CHECK(r.size() == 1 && r[0] == 0);
	CHECK(rank_bots("zzz", bots).empty());
	// an id match beats a role match
	const std::vector<BotOption> two = { { "docs", "Quill", "writes the review notes" }, { "review", "Revi", "" } };
	r = rank_bots("review", two);
	CHECK(r.size() == 2 && r[0] == 1);
}

void test_note() {
	CHECK(direct_note("frontend", "fix the button", "running", {}, {}) ==
		"[Direct to @frontend] task: \"fix the button\" \xE2\x86\x92 still running (the user follows it in this chat)");
	CHECK(direct_note("frontend", "fix\nthe   button", "done", "READY", "Fixed the handler\nin Button.tsx") ==
		"[Direct to @frontend] task: \"fix the button\" \xE2\x86\x92 READY: Fixed the handler in Button.tsx");
	CHECK(direct_note("frontend", "x", "done", {}, {}) == "[Direct to @frontend] task: \"x\" \xE2\x86\x92 done");
	CHECK(direct_note("frontend", "x", "failed", "ERROR", "boom") == "[Direct to @frontend] task: \"x\" \xE2\x86\x92 failed ERROR: boom");
	CHECK(direct_note("frontend", "x", "stopped", {}, {}) == "[Direct to @frontend] task: \"x\" \xE2\x86\x92 stopped");
	CHECK(direct_note("frontend", "x", "stopped", {}, "stopped") == "[Direct to @frontend] task: \"x\" \xE2\x86\x92 stopped");
	// long ones are cut (on a character)
	const std::string long_report(2000, 'a');
	const std::string n = direct_note("frontend", std::string(500, 'b'), "done", {}, long_report);
	CHECK(n.size() < 700);
	CHECK(n.find("\xE2\x80\xA6") != std::string::npos);

	CHECK(notes_block({}).empty());
	const std::string b = notes_block({ "[Direct to @a] task: \"x\" \xE2\x86\x92 done", "[Direct to @b] task: \"y\" \xE2\x86\x92 done" });
	CHECK(b.starts_with("<odin-context>\n"));
	CHECK(b.find("- [Direct to @a]") != std::string::npos && b.find("- [Direct to @b]") != std::string::npos);
	CHECK(b.ends_with("</odin-context>\n\n"));
}

} // namespace

int main() {
	test_parse();
	test_split();
	test_ranges();
	test_rank();
	test_note();
	std::fprintf(stderr, "direct_route: %d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
