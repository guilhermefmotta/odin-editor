// workspace/sidebar_layout (Settings › Sidebar: which panels show, their order) and the event
// log of LIVE AGENTS (panels/panel_model: every engine, its badge, sessions that are over).
#include "core/config.hpp"
#include "core/toml_edit.hpp"
#include "panels/panel_model.hpp"
#include "workspace/sidebar_layout.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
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

using Ids = std::vector<std::string>;

void test_defaults() {
	using namespace ed::sidebar;
	const Ids d = default_order({ "panel.ci", "panel.jira" });
	// the built-in ones in the order they always had, the external ones before OUTLINE
	CHECK((d == Ids{ "team", "files", "workspaces", "ai", "live", "panel.ci", "panel.jira", "outline" }));
	CHECK(!builtin("places")); // SESSION PLACES lives in FILE EXPLORER
	CHECK(builtin("team") && !off_by_default("team")); // TEAM & BOTS: on top
	CHECK(default_order({}).size() == builtin_panels().size());
	CHECK(builtin("live") && builtin("live")->title == "Live Bots");
	CHECK(!builtin("claude") && !builtin("panel.ci"));
	CHECK(external_id("ci") == "panel.ci");
	Layout none;
	CHECK(none.is_default());
	CHECK(none.arrange(d) == d); // nothing written: the default order
	// FILE EXPLORER (the Files modal has the tree) and LIVE BOTS are off by default, the others on
	for (const std::string& id : d) CHECK(none.is_hidden(id) == (id != "team" && id != "workspaces" && !id.starts_with("panel.")));
	CHECK(off_by_default("files") && off_by_default("live") && off_by_default("ai") && off_by_default("outline") && !off_by_default("workspaces"));
}

void test_off_by_default() {
	using namespace ed::sidebar;
	// a layout saved by an older version (no `shown`): the two panels are hidden there too, the
	// rest of it (order, hidden) kept as it was
	const Layout old = normalized({ "files", "team", "live", "ai" }, { "outline" });
	CHECK(old.is_hidden("files") && old.is_hidden("live") && old.is_hidden("outline"));
	CHECK(old.is_hidden("ai") && !old.is_hidden("workspaces"));
	CHECK((old.order == Ids{ "files", "team", "live", "ai" }));
	// turned on again (Settings › Sidebar): written to `shown`, and it stays on
	Layout l = old;
	CHECK(l.set_hidden("files", false));
	CHECK(!l.is_hidden("files") && l.is_hidden("live"));
	CHECK((l.shown == Ids{ "files" }));
	CHECK(!l.set_hidden("files", false)); // no change
	const Layout reread = normalized(l.order, l.hidden, l.shown);
	CHECK(!reread.is_hidden("files") && reread.is_hidden("live"));
	CHECK(!reread.is_default());
	// off again: out of `shown`, nothing added to `hidden`
	CHECK(l.set_hidden("files", true));
	CHECK(l.is_hidden("files") && l.shown.empty() && (l.hidden == Ids{ "outline" }));
	// an older `hidden` entry for it goes with turning it on (hidden wins otherwise)
	Layout h = normalized({}, { "live" }, {});
	CHECK(h.is_hidden("live"));
	CHECK(h.set_hidden("live", false));
	CHECK(!h.is_hidden("live") && h.hidden.empty() && (h.shown == Ids{ "live" }));
	// `shown` only turns on the panels that are off by default; blanks, repeats, old ids cleaned
	const Layout s = normalized({}, {}, { "team", " live", "live", "panel.claude", "", "outline" });
	CHECK((s.shown == Ids{ "live", "outline" }));
	CHECK(!s.is_hidden("outline") && s.is_hidden("ai"));
	CHECK(normalized({}, {}, { "team" }).is_default());
	// reset (the default layout): both off again
	Layout reset;
	CHECK(reset.is_hidden("files") && reset.is_hidden("live"));
}

void test_parse() {
	using namespace ed::sidebar;
	// blanks, spaces and repeats dropped; the older id of LIVE AGENTS renamed
	const Layout l = normalized({ " files", "", "panel.claude", "files", "team" }, { "outline", "outline", "claude", " " });
	CHECK((l.order == Ids{ "files", "live", "team" }));
	CHECK((l.hidden == Ids{ "outline", "live" }));
	CHECK(l.is_hidden("live") && l.is_hidden("outline") && l.is_hidden("ai"));
	CHECK(l.is_hidden("files")); // off by default (no `shown`)
	CHECK(!l.is_default());
	CHECK(normalized({}, {}).is_default());
	// PLACES, a panel of older versions (now SESSION PLACES in FILE EXPLORER): dropped from both lists
	const Layout old = normalized({ "team", "places", "files" }, { "places" });
	CHECK((old.order == Ids{ "team", "files" }));
	CHECK(old.hidden.empty());
	// TEAM & BOTS (retired: its bots under each WORKSPACES row): an order / hidden / shown naming it reads
	// as if it did not (a config that hid it is the default layout; nothing counted hidden)
	const Layout team = normalized({ "team" }, { "team" }, { "team" });
	CHECK(!team.is_default() && team.is_hidden("team") && team.shown.empty()); // hidden by the user: stays so
	// an order written while it was away: on top
	CHECK((normalized({ "workspaces", "files" }, {}).arrange({ "team", "files", "workspaces" }) == Ids{ "team", "workspaces", "files" }));
	CHECK((normalized({ "ai", "team", "files" }, { "team", "outline" }).hidden == Ids{ "team", "outline" }));
}

void test_order() {
	using namespace ed::sidebar;
	const Ids present = default_order({ "panel.ci" });
	// the ones named first as named; the others after the panel before them by default
	Layout l;
	l.order = { "outline", "files" };
	CHECK((l.arrange(present) == Ids{ "team", "outline", "files", "workspaces", "ai", "live", "panel.ci" }));
	// each unnamed one right after the panel before it by default, wherever that one went
	l.order = { "ai", "files" };
	CHECK((l.arrange(present) == Ids{ "team", "ai", "live", "panel.ci", "outline", "files", "workspaces" }));
	// the usual case: a full order saved, then a new external panel: after its neighbour (LIVE AGENTS)
	l.order = { "outline", "files", "live", "ai" };
	CHECK((l.arrange(present) == Ids{ "team", "outline", "files", "workspaces", "live", "panel.ci", "ai" }));
	// a panel not there now (LIVE AGENTS off, a panel removed) is skipped but kept in the order
	l.order = { "panel.gone", "files", "ai" };
	const Ids few = { "ai", "files", "outline" };
	CHECK((l.arrange(few) == Ids{ "files", "outline", "ai" }));
	// moving: the order written in full, unknown ids kept at the end
	CHECK(l.move(few, "outline", 0));
	CHECK((l.arrange(few) == Ids{ "outline", "files", "ai" }));
	CHECK((l.order == Ids{ "outline", "files", "ai", "panel.gone" }));
	CHECK(!l.move(few, "outline", 0));   // already there
	CHECK(!l.move(few, "missing", 1));   // not a panel there
	CHECK(l.move(few, "outline", 99));   // clamped to the end
	CHECK((l.arrange(few) == Ids{ "files", "ai", "outline" }));
	// a move from the default order writes it out; to the same place changes nothing
	Layout d;
	CHECK(!d.move(present, "team", 0));
	CHECK(d.order.empty());
	CHECK(d.move(present, "files", 3));
	CHECK((d.arrange(present) == Ids{ "team", "workspaces", "ai", "files", "live", "panel.ci", "outline" }));
}

void test_hidden() {
	using namespace ed::sidebar;
	Layout l;
	CHECK(l.set_hidden("workspaces", true));
	CHECK(!l.set_hidden("workspaces", true)); // no change
	CHECK(l.is_hidden("workspaces"));
	CHECK(l.set_hidden("panel.unknown", true)); // unknown ids are kept too
	CHECK(l.set_hidden("workspaces", false));
	CHECK((l.hidden == Ids{ "panel.unknown" }));
	CHECK(!l.set_hidden("", true));
	// hidden panels keep their place in the order
	l.order = { "files", "ai" };
	l.set_hidden("files", true);
	CHECK(l.arrange({ "ai", "files" }).front() == "files");
}

void test_config_round_trip(const std::filesystem::path& dir) {
	// what Settings writes ([sidebar] order / hidden through toml_edit) is what the editor reads
	std::string text = "# mine\n[editor]\ntab_size = 2\n";
	text = ed::toml_edit::set(text, "sidebar", "order", ed::toml_edit::string_array({ "files", "team", "panel.x" }));
	text = ed::toml_edit::set(text, "sidebar", "hidden", ed::toml_edit::string_array({ "outline" }));
	text = ed::toml_edit::set(text, "sidebar", "shown", ed::toml_edit::string_array({ "files" }));
	CHECK(text.find("# mine") != std::string::npos);
	const std::filesystem::path file = dir / "editor.toml";
	{
		std::ofstream out(file, std::ios::binary);
		out << text;
	}
	ed::Config c;
	c.load_file(file);
	CHECK((c.sidebar_order == Ids{ "files", "team", "panel.x" }));
	// a config written before TEAM & BOTS went (its id in the order): read without it, nothing breaks
	CHECK((ed::sidebar::normalized(c.sidebar_order, c.sidebar_hidden, c.sidebar_shown).order == Ids{ "files", "team", "panel.x" }));
	CHECK((c.sidebar_hidden == Ids{ "outline" }));
	CHECK((c.sidebar_shown == Ids{ "files" }));
	CHECK(!ed::sidebar::normalized(c.sidebar_order, c.sidebar_hidden, c.sidebar_shown).is_hidden("files"));
	CHECK(c.tab_size == 2);
	// reset: both lists empty again
	text = ed::toml_edit::set(text, "sidebar", "order", ed::toml_edit::string_array({}));
	text = ed::toml_edit::set(text, "sidebar", "hidden", ed::toml_edit::string_array({}));
	text = ed::toml_edit::set(text, "sidebar", "shown", ed::toml_edit::string_array({}));
	{
		std::ofstream out(file, std::ios::binary);
		out << text;
	}
	ed::Config fresh;
	fresh.load_file(file);
	CHECK(fresh.sidebar_order.empty() && fresh.sidebar_hidden.empty() && fresh.sidebar_shown.empty());
	CHECK(ed::sidebar::normalized(fresh.sidebar_order, fresh.sidebar_hidden, fresh.sidebar_shown).is_default());
}

void test_live_agents() {
	using namespace ed::panels;
	CHECK(parse_utc("1970-01-01T00:00:00Z") == 0);
	CHECK(parse_utc("2026-12-10T08:30:00Z") == 1796891400LL);
	CHECK(parse_utc("t1") == -1 && parse_utc("2026-13-10T08:30:00Z") == -1);
	// the plugin's hooks (no engine: Claude Code) and the editor's own sessions on other engines
	const char* log = "{\"session\":\"a\",\"cwd\":\"/w/a\",\"event\":\"Stop\",\"time\":\"2026-12-10T08:00:00Z\",\"message\":\"\"}\n"
					  "{\"session\":\"b\",\"cwd\":\"/w/b\",\"event\":\"Notification\",\"time\":\"2026-12-10T09:00:00Z\",\"message\":\"needs you\",\"engine\":\"codex\",\"source\":\"editor\"}\n"
					  "{\"session\":\"c\",\"cwd\":\"/w/c\",\"event\":\"Stop\",\"time\":\"2026-12-01T09:00:00Z\",\"message\":\"\",\"engine\":\"kiro\"}\n"
					  "{\"session\":\"d\",\"cwd\":\"/w/d\",\"event\":\"Stop\",\"time\":\"t9\",\"message\":\"\"}\n";
	const PanelState all = claude_events_panel(log);
	CHECK(all.items.size() == 4 && all.title == "Live Bots");
	CHECK(all.items[0].id == "b" && all.items[0].badge == "codex" && all.items[0].state == ItemState::Attention);
	for (const Item& i : all.items) {
		if (i.id == "a" || i.id == "d") CHECK(i.badge == "claude");
		if (i.id == "c") CHECK(i.badge == "kiro");
	}
	// twelve hours: the session of a week ago is over; a time that cannot be read is kept
	const long long now = parse_utc("2026-12-10T10:00:00Z");
	const PanelState live = claude_events_panel(log, 50, now, 12 * 3600);
	CHECK(live.items.size() == 3);
	for (const Item& i : live.items) CHECK(i.id != "c");
	// a waiting session without a message: engine-neutral words
	const PanelState w = claude_events_panel("{\"session\":\"x\",\"cwd\":\"/w/x\",\"event\":\"Notification\",\"time\":\"\",\"message\":\"\"}\n");
	CHECK(w.items.size() == 1 && w.items[0].message == "Waiting for you");
	// an editor session's events carry its engine's pid (LIVE BOTS' X in another window); the last one counts
	const PanelState pw = claude_events_panel("{\"session\":\"p\",\"event\":\"Notification\",\"pid\":4242}\n"
											  "{\"session\":\"p\",\"event\":\"Notification\",\"pid\":4343}\n"
											  "{\"session\":\"q\",\"event\":\"Notification\"}\n");
	CHECK(pw.items.size() == 2);
	for (const Item& i : pw.items) CHECK(i.pid == (i.id == "p" ? 4343 : 0));
}

} // namespace

int main() {
	const std::filesystem::path dir = std::filesystem::temp_directory_path() / "odin-unit-sidebar";
	std::error_code error;
	std::filesystem::remove_all(dir, error);
	std::filesystem::create_directories(dir, error);
	test_defaults();
	test_parse();
	test_order();
	test_hidden();
	test_off_by_default();
	test_config_round_trip(dir);
	test_live_agents();
	std::filesystem::remove_all(dir, error);
	std::printf("%d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
