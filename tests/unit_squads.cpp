// Teams of bots (src/team/squads, docs/plans/bot-teams.md): ids from names, the active team's isolation
// (its bots only, Maestro always; its skills when it names some), rename / remove / select, the JSON kept.
#include "team/squads.hpp"

#include <cstdio>
#include <string>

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

using namespace ed::team;

void test_ids() {
	CHECK(squad_id("Team MKT") == "team-mkt");
	CHECK(squad_id("  Impl  ") == "impl");
	CHECK(squad_id("Dev & Ops!") == "dev-ops");
	CHECK(squad_id("") == "team");
	CHECK(squad_id("***") == "team");
	Squads s;
	CHECK(s.add("Impl").id == "impl");
	CHECK(s.add("impl").id == "impl-2");
	CHECK(s.add("IMPL").id == "impl-3");
	CHECK(s.add("   ").name == "Team");
}

void test_isolation() {
	CHECK(in_squad(nullptr, "gito", false)); // no team: every bot
	CHECK(squad_skill(nullptr, "graphify"));
	Squad mkt{ "mkt", "MKT", { "copy", "seo" }, {}, "" };
	CHECK(in_squad(&mkt, "copy", false));
	CHECK(!in_squad(&mkt, "gito", false));
	CHECK(in_squad(&mkt, "maestro", true)); // Maestro is in every team
	CHECK(squad_skill(&mkt, "anything")); // names no skill: every skill
	mkt.skills = { "brand-voice" };
	CHECK(squad_skill(&mkt, "brand-voice"));
	CHECK(!squad_skill(&mkt, "graphify"));
	CHECK(squad_title(nullptr) == "Team & Bots");
	CHECK(squad_title(&mkt) == "Team & Bots (MKT)");
}

void test_edit() {
	Squads s;
	s.add("Impl");
	s.add("MKT");
	CHECK(s.current() == nullptr);
	CHECK(s.select("mkt") && s.current() && s.current()->name == "MKT");
	CHECK(!s.select("nope") && s.active == "mkt"); // unknown: the selection stays
	CHECK(s.rename("mkt", " Marketing ") && s.find("mkt")->name == "Marketing");
	CHECK(!s.rename("mkt", "  ")); // a name is needed
	CHECK(s.remove("mkt") && s.active.empty() && !s.current()); // the active one gone: none active
	CHECK(!s.remove("mkt"));
	CHECK(s.select("") && s.active.empty());
}

void test_json() {
	Squads s;
	Squad& impl = s.add("Impl");
	impl.bots = { "gito", "cavecrew-builder" };
	Squad& mkt = s.add("Team MKT");
	mkt.bots = { "copy" };
	mkt.skills = { "brand-voice" };
	mkt.workflow = "campaign";
	s.select("team-mkt");
	const auto back = parse_squads(squads_json(s));
	CHECK(back && back->active == "team-mkt" && back->list.size() == 2);
	CHECK(back && back->list[0].bots.size() == 2 && back->list[0].skills.empty());
	CHECK(back && back->list[1].skills.size() == 1 && back->list[1].workflow == "campaign");
	CHECK(!parse_squads("not json") && parse_squads("{}") && parse_squads("{}")->list.empty());
	// a deleted active team, duplicates, a team with only a name, repeated bots
	const auto odd = parse_squads(R"({"active":"gone","teams":[{"name":"A b","bots":["x","x",""]},{"id":"a-b","name":"dup"}]})");
	CHECK(odd && odd->active.empty() && odd->list.size() == 1);
	CHECK(odd && odd->list[0].id == "a-b" && odd->list[0].bots.size() == 1);
}

} // namespace

int main() {
	test_ids();
	test_isolation();
	test_edit();
	test_json();
	std::printf("%d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
