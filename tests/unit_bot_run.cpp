// Unit tests of bots on every engine (M7): a bot's `models:` per engine in its frontmatter, the one resolver of
// a run's engine and model (team/bot_run), sign-in as files and variables say (engine/signed_in), the setup
// grid (team/engine_grid_model), the skills carried in words (team/skill_carry) and which ones may be copied
// into an engine's own folder (engine/bot_skills). Files are in a temporary folder.
#include "engine/bot_skills.hpp"
#include "engine/run_facts.hpp"
#include "team/bot_run.hpp"
#include "team/engine_grid_model.hpp"
#include "team/skill_carry.hpp"
#include "team/teammate.hpp"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <optional>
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

namespace fs = std::filesystem;
using namespace ed;
using namespace ed::team;

void write(const fs::path& p, const std::string& text) {
	fs::create_directories(p.parent_path());
	std::ofstream(p, std::ios::binary) << text;
}

bool has(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }

RunFacts facts() {
	RunFacts f;
	f.default_engine = "claude";
	f.engines = {
		{ "claude", "Claude", true, true, { "opus", "sonnet", "haiku", "Opus 5.5" } },
		{ "codex", "Codex", true, true, { "gpt-5", "astra" } },
		{ "agy", "Antigravity", true, true, { "gemini-pro" } },
		{ "kiro", "Kiro", false, true, {} },
	};
	return f;
}

Teammate bot(const char* id, const char* engine = "", const char* model = "") {
	Teammate t;
	t.id = id;
	t.name = id;
	t.name[0] = static_cast<char>(t.name[0] - 'a' + 'A');
	t.engine = engine;
	t.model = model;
	t.enabled = true;
	return t;
}

void test_frontmatter() {
	using Models = std::vector<std::pair<std::string, std::string>>;
	Teammate t = bot("revi", "codex", "gpt-5");
	t.description = "Reviews";
	t.models = { { "claude", "opus" }, { "codex", "gpt-5" }, { "agy", "default" } };
	for (const bool editor_keys : { true, false }) {
		const std::string md = to_markdown(t, editor_keys);
		const auto back = parse_markdown(md);
		CHECK(back && back->models == t.models);
		CHECK(back && to_markdown(*back, editor_keys) == md);
	}
	// as a person writes it: a block, one line, braces
	const auto block = parse_markdown("---\nname: x\nmodels:\n  claude: opus\n  codex: gpt-5\ndescription: after it\n---\nBody\n");
	CHECK(block && (block->models == Models{ { "claude", "opus" }, { "codex", "gpt-5" } }) && block->description == "after it");
	CHECK((parse_models("{ claude: opus, codex: gpt-5 }") == Models{ { "claude", "opus" }, { "codex", "gpt-5" } }));
	CHECK((parse_models(models_text(t.models)) == t.models));
	// an id with a colon or a slash keeps it
	CHECK((parse_models("opencode: ollama/qwen:7b") == Models{ { "opencode", "ollama/qwen:7b" } }));
	// the old single `model:` still loads, with nothing added when it is written again
	const auto old = parse_markdown("---\nname: x\ndescription: d\nengine: codex\nmodel: astra\n---\nBody\n");
	CHECK(old && old->models.empty() && old->model == "astra" && !has(to_markdown(*old), "models:"));
	CHECK(old && model_on(*old, "codex", facts()) == "astra" && model_on(*old, "claude", facts()).empty());
}

void test_models() {
	const RunFacts f = facts();
	Teammate t = bot("revi", "codex", "gpt-5");
	t.models = { { "claude", "opus" } };
	CHECK(model_on(t, "claude", f, "haiku") == "haiku"); // asked for
	CHECK(model_on(t, "claude", f, "default").empty());
	CHECK(model_on(t, "claude", f) == "opus");  // models[engine]
	CHECK(model_on(t, "codex", f) == "gpt-5");  // `model` of its own engine
	CHECK(model_on(t, "agy", f).empty());       // neither: the engine's default
	t.models.emplace_back("codex", "astra");
	CHECK(model_on(t, "codex", f) == "astra"); // the engine's own entry wins over `model`
	t.models.back().second = "default";
	CHECK(model_on(t, "codex", f).empty());
	// no engine of its own: `model` is the engine's it belongs to
	CHECK(model_on(bot("a", "", "opus"), "claude", f) == "opus" && model_on(bot("a", "", "opus"), "codex", f).empty());
	CHECK(model_on(bot("a", "", "gpt-5"), "codex", f) == "gpt-5" && model_on(bot("a", "", "gpt-5"), "claude", f).empty());
	CHECK(model_on(bot("a", "", "private-1"), "claude", f) == "private-1" && model_on(bot("a", "", "private-1"), "codex", f).empty()); // the default engine's
	// an opus left on a Codex bot is never sent to Codex
	CHECK(model_on(bot("a", "codex", "opus"), "codex", f).empty() && model_on(bot("a", "codex", "claude-opus-5-5"), "codex", f).empty());
	// an id nobody lists, on the bot's own engine: the user's word
	CHECK(model_on(bot("a", "codex", "o9-preview"), "codex", f) == "o9-preview" && model_on(bot("a", "codex", "o9-preview"), "claude", f).empty());
	// a Claude Code agent file read while Codex is the default: its model is Claude Code's
	RunFacts codex = f;
	codex.default_engine = "codex";
	Teammate own = bot("a", "", "sonnet");
	own.origin = "claude";
	CHECK(model_on(own, "claude", codex) == "sonnet" && model_on(own, "codex", codex).empty());
	// no pair of an engine and another's listed model comes out, whatever the bot says
	for (const char* engine : { "", "claude", "codex", "agy", "kiro" })
		for (const char* model : { "", "opus", "gpt-5", "astra", "gemini-pro" })
			for (const EngineFact& on : f.engines)
				for (const EngineFact& other : f.engines) {
					const std::string m = model_on(bot("a", engine, model), on.id, f);
					if (on.id != other.id && !m.empty()) CHECK(std::find(other.models.begin(), other.models.end(), m) == other.models.end());
				}
}

// what a run asked for by hand, by a stage, by the bot, by the session comes to (the checks delegate_run had)
void test_plan() {
	const RunFacts f = facts();
	const Teammate revi = bot("revi", "", "opus");
	const RunOn review{ "codex", "astra" };
	RunPlan p = plan_run(revi, {}, review, "claude", f);
	CHECK(p.engine == "codex" && p.model == "astra" && !p.given_model && p.note.empty());
	p = plan_run(revi, { "agy", "" }, review, "claude", f); // the engine asked for wins; the stage's model is Codex's
	CHECK(p.engine == "agy" && p.model.empty());
	p = plan_run(revi, {}, std::nullopt, "claude", f);
	CHECK(p.engine == "claude" && p.model == "opus");
	p = plan_run(revi, {}, RunOn{ "codex", "" }, "claude", f);
	CHECK(p.engine == "codex" && p.model.empty()); // opus is no Codex model
	p = plan_run(revi, {}, RunOn{ "", "sonnet" }, "claude", f);
	CHECK(p.engine == "claude" && p.model == "sonnet");
	p = plan_run(bot("x", "codex", "o4"), {}, std::nullopt, "claude", f);
	CHECK(p.engine == "codex" && p.model == "o4");
	p = plan_run(bot("x"), {}, std::nullopt, "", f);
	CHECK(p.engine == "claude" && p.model.empty());
	CHECK(plan_run(bot("x"), {}, std::nullopt, "", RunFacts{}).engine.empty());
	p = plan_run(bot("x", "", "haiku"), {}, std::nullopt, "codex", f);
	CHECK(p.engine == "codex" && p.model.empty());
	p = plan_run(bot("x", "", "haiku"), {}, std::nullopt, "claude", f);
	CHECK(p.model == "haiku");
	p = plan_run(revi, { "codex", "astra" }, std::nullopt, "claude", f);
	CHECK(p.engine == "codex" && p.model == "astra" && p.given_model);
}

void test_preference() {
	RunFacts f = facts();
	Teammate t = bot("revi", "codex", "gpt-5");
	t.models = { { "claude", "sonnet" } };
	CHECK(plan_run(t, {}, std::nullopt, "claude", f).engine == "codex");
	// missing: the session's engine, with its own model there, said in one line
	f.engines[1].installed = false;
	RunPlan p = plan_run(t, {}, std::nullopt, "agy", f);
	CHECK(p.engine == "agy" && p.model.empty() && p.wanted == "codex" && p.note == "Codex is not installed: Revi runs on Antigravity.");
	p = plan_run(t, {}, std::nullopt, "", f); // no session: the default one
	CHECK(p.engine == "claude" && p.model == "sonnet");
	p = plan_run(t, { "", "gpt-5" }, std::nullopt, "claude", f); // a model asked for Codex stays behind
	CHECK(p.engine == "claude" && p.model == "sonnet" && !p.given_model);
	p = plan_run(bot("x"), {}, RunOn{ "codex", "gpt-5" }, "claude", f); // a stage's engine too
	CHECK(p.engine == "claude" && p.model.empty() && !p.note.empty());
	f.engines[1].installed = true;
	f.engines[1].signed_in = false;
	p = plan_run(t, {}, std::nullopt, "claude", f);
	CHECK(p.engine == "claude" && has(p.note, "Codex is not signed in"));
	CHECK(!has(p.note, "\n"));
	// the session's is out too: the default one, else any that works
	p = plan_run(t, {}, std::nullopt, "kiro", f);
	CHECK(p.engine == "claude");
	f.engines[0].signed_in = false;
	CHECK(plan_run(t, {}, std::nullopt, "kiro", f).engine == "agy");
	f.engines[2].installed = false; // nothing works: the one it prefers, whose own error says why
	p = plan_run(t, {}, std::nullopt, "kiro", f);
	CHECK(p.engine == "codex" && p.note.empty());
	// not one of the engines picked: the session's; asked for by hand, it runs there
	f = facts();
	f.picked = { "claude", "agy" };
	p = plan_run(t, {}, std::nullopt, "claude", f);
	CHECK(p.engine == "claude" && has(p.note, "not one of your engines"));
	CHECK(plan_run(t, { "codex", "" }, std::nullopt, "claude", f).engine == "codex");
	CHECK(plan_run(t, {}, std::nullopt, "codex", f).engine == "codex"); // the session is on it already
	CHECK(plan_run(bot("x", "nope"), {}, std::nullopt, "claude", facts()).engine == "claude");
}

void test_settings() {
	const RunFacts f = facts();
	Teammate t = bot("revi", "codex", "gpt-5");
	set_model_on(t, "claude", "opus", f);
	CHECK(model_on(t, "claude", f) == "opus" && model_on(t, "codex", f) == "gpt-5" && t.model == "gpt-5");
	set_model_on(t, "codex", "astra", f); // `model:` in step: what an older reader sees
	CHECK(t.model == "astra" && model_on(t, "codex", f) == "astra");
	set_model_on(t, "codex", "", f);
	CHECK(t.model.empty() && model_on(t, "codex", f).empty() && model_on(t, "claude", f) == "opus");
	// the default asked for on an engine whose model is still said elsewhere: written out
	Teammate plain = bot("a", "", "private-1");
	plain.models = { { "claude", "opus" } };
	plain.origin = "codex";
	set_model_on(plain, "claude", "", f);
	CHECK(model_on(plain, "claude", f).empty());
	Teammate shared = bot("a", "", "opus");
	set_model_on(shared, "claude", "default", f);
	CHECK(model_on(shared, "claude", f).empty());
	// a move to another engine and back keeps each one's model
	Teammate m = bot("a", "claude", "opus");
	set_preferred_engine(m, "codex", f);
	CHECK(m.engine == "codex" && m.model.empty() && model_on(m, "claude", f) == "opus");
	set_model_on(m, "codex", "gpt-5", f);
	set_preferred_engine(m, "claude", f);
	CHECK(m.model == "opus" && model_on(m, "claude", f) == "opus" && model_on(m, "codex", f) == "gpt-5");
	for (const char* e : { "claude", "codex", "agy" })
		for (const char* v : { "", "opus", "gpt-5" }) {
			Teammate x = bot("a", "codex", "gpt-5");
			set_model_on(x, e, v, f);
			CHECK(model_on(x, e, f) == v);
		}
}

void test_signed_in(const fs::path& dir) {
	engine::EngineProfile p;
	const auto none = [](const std::string&) { return false; };
	p.id = "claude";
	CHECK(engine::signed_in(p, dir, none)); // nothing to look at: cannot be told
	p.id = "codex";
	p.credential_files = { ".codex/auth.json" };
	p.credential_env = { "OPENAI_API_KEY" };
	CHECK(!engine::signed_in(p, dir, none));
	CHECK(engine::signed_in(p, dir, [](const std::string& v) { return v == "OPENAI_API_KEY"; }));
	write(dir / "ch" / "config.toml", "cli_auth_credentials_store = \"keyring\"\n");
	CHECK(engine::signed_in(p, dir, none, (dir / "ch").string()));
	write(dir / ".codex" / "auth.json", "{}");
	CHECK(engine::signed_in(p, dir, none));
	p.id = "opencode";
	p.credential_files = { "nowhere.json" };
	CHECK(engine::signed_in(p, dir, none)); // its free models
}

void test_grid() {
	RunFacts f = facts();
	Teammate maestro = bot("maestro");
	maestro.orchestrator = true;
	Teammate revi = bot("revi", "codex", "gpt-5");
	revi.models = { { "claude", "Opus" }, { "agy", "typed-1" } };
	Teammate off = bot("off", "agy");
	off.enabled = false;
	const std::vector<Teammate> team = { revi, maestro, off };
	// the first step: the default engine and the ones the bots use, until the user picked
	CHECK((suggested_engines({ maestro, bot("x", "codex") }, f) == std::vector<std::string>{ "claude", "codex" }));
	f.picked = { "agy", "kiro" };
	CHECK((suggested_engines(team, f) == std::vector<std::string>{ "agy" })); // kiro is not installed
	f.picked.clear();
	const auto choices = [](const std::string& e) {
		return e == "claude" ? std::vector<ModelEntry>{ { "", "Default (opus)" }, { "opus", "Opus" }, { "sonnet", "Sonnet" } }
			: e == "codex"   ? std::vector<ModelEntry>{ { "gpt-5", "GPT-5" }, { "astra", "Astra" } }
							 : std::vector<ModelEntry>{};
	};
	const EngineGrid g = make_grid(team, { "claude", "codex", "agy" }, f, choices);
	CHECK(g.columns.size() == 3 && g.rows.size() == 2 && g.rows[0].bot == "maestro" && g.rows[1].bot == "revi");
	for (const GridColumn& c : g.columns) CHECK(c.choices.front().value.empty() && c.choices.front().label == "Default");
	CHECK((g.rows[1].models == std::vector<std::string>{ "opus", "gpt-5", "typed-1" })); // prefilled, as the list writes it
	CHECK(g.columns[2].choices.back().value == "typed-1");
	CHECK(grid_changes(g, g).empty());
	EngineGrid edited = g;
	edited.rows[1].models[0] = "sonnet";
	edited.rows[0].models[1] = "astra";
	const auto changes = grid_changes(g, edited);
	CHECK(changes.size() == 2 && changes[0].bot == "maestro" && changes[1].models.size() == 1 && changes[1].models[0].first == "claude" && changes[1].models[0].second == "sonnet");
	// Back, another set of engines, Next: what was picked stays
	EngineGrid again = make_grid(team, { "codex", "claude" }, f, choices);
	carry_picks(edited, again);
	CHECK(again.rows[0].models[0] == "astra" && again.rows[1].models[1] == "sonnet" && again.rows[1].models[0] == "gpt-5");
	EngineGrid narrow = make_grid(team, { "codex" }, f, [](const std::string&) { return std::vector<ModelEntry>{}; });
	carry_picks(edited, narrow); // its list not in yet: the pick is offered
	CHECK(narrow.rows[0].models[0] == "astra" && narrow.columns[0].choices.back().value == "astra");
	// saved: each engine then gives its own
	Teammate saved = revi;
	for (const auto& [e, m] : changes[1].models) set_model_on(saved, e, m, f);
	CHECK(model_on(saved, "claude", f) == "sonnet" && model_on(saved, "codex", f) == "gpt-5" && model_on(saved, "agy", f) == "typed-1");
}

void test_skills(const fs::path& dir) {
	using engine::SkillSource;
	using engine::SkillState;
	const fs::path user = dir / "user", project = dir / "project", target = dir / "engine";
	write(user / "review" / "SKILL.md", "---\nname: review\ndescription: How we review\n---\nREVIEW STEPS\n");
	write(project / "deploy" / "SKILL.md", "---\nname: deploy\ndescription: How this repository ships\n---\nDEPLOY STEPS\n");
	SkillSource mine{ "review", user / "review", "Claude Code \xC2\xB7 user" };
	SkillSource theirs{ "deploy", project / "deploy", "a project" };
	theirs.shared = false;
	const std::vector<SkillSource> sources = { mine, theirs };
	// the user's is copied into the engine's (global) folder, the project's never
	const auto r = engine::publish_bot_skills({ "review", "deploy", "gone" }, sources, target);
	CHECK((r.written == std::vector<std::string>{ "review" }) && (r.carried == std::vector<std::string>{ "deploy" }) && (r.unknown == std::vector<std::string>{ "gone" }));
	CHECK(fs::exists(target / "review" / "SKILL.md") && !fs::exists(target / "deploy"));
	const auto st = engine::bot_skills_status({ "review", "deploy", "gone" }, sources, target);
	CHECK(st.skills.size() == 3 && st.skills[0].state == SkillState::Available && st.skills[1].state == SkillState::Carried && st.skills[2].state == SkillState::Unknown);
	CHECK(st.available() == 2 && st.publishable() == 0);
	// an engine with no skills folder: carried
	CHECK(engine::bot_skills_status({ "review" }, sources, {}).skills[0].state == SkillState::Carried);
	// an older Odin's copy of a project's skill goes; the user's own folder of that name stays
	SkillSource before = theirs;
	before.shared = true;
	engine::publish_bot_skills({ "deploy" }, { before }, target);
	CHECK(engine::is_published_copy(target / "deploy") && !engine::is_published_copy(user / "review"));
	write(target / "own" / "SKILL.md", "---\nname: own\n---\nMine\n");
	const auto pruned = engine::prune_bot_skills(target, sources);
	CHECK((pruned == std::vector<std::string>{ "deploy" }) && !fs::exists(target / "deploy") && fs::exists(target / "own" / "SKILL.md") && fs::exists(target / "review"));
	SkillSource own_too{ "own", user / "review", "user" };
	engine::publish_bot_skills({ "own" }, { own_too }, target);
	std::ifstream in(target / "own" / "SKILL.md");
	const std::string text((std::istreambuf_iterator<char>(in)), {});
	CHECK(has(text, "Mine")); // never overwritten

	// in words: the used one whole, the others by name and file
	const std::string carried = carried_skills({ "deploy" }, sources, true);
	CHECK(has(carried, "DEPLOY STEPS") && !has(carried, "REVIEW STEPS") && has(carried, "review") && has(carried, "How we review"));
	CHECK(!has(carried_skills({ "deploy" }, sources, false), "How we review"));
	CHECK(carried_skills({}, sources, false).empty() && carried_skills({ "gone" }, {}, false).empty());
	CarryLimits small;
	small.total = 5;
	CHECK(!has(carried_skills({ "deploy", "review" }, sources, false, small), "REVIEW STEPS"));
}

} // namespace

int main() {
	const fs::path dir = fs::temp_directory_path() / "odin-bot-run-test";
	std::error_code ec;
	fs::remove_all(dir, ec);
	fs::create_directories(dir, ec);
	test_frontmatter();
	test_models();
	test_plan();
	test_preference();
	test_settings();
	test_signed_in(dir / "home");
	test_grid();
	test_skills(dir / "skills");
	fs::remove_all(dir, ec);
	std::printf("unit_bot_run: %d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
