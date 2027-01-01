// Unit tests of bots that move between engines (M10): team/bot_move (the skills a bot uses, the redirects
// of Claude Code's own sub-agent calls and the hook's answer, the workflow file's drift and engine rules,
// test runs), engine/bot_skills (skills published to an engine's folder in a temporary HOME: hash-stamped,
// an edited copy never overwritten unasked, the user's own folder never touched), the plugin's hooks.json
// and flow::note_ran (the engine / model that actually ran).
#include "engine/bot_skills.hpp"
#include "flow/flow_model.hpp"
#include "panels/claude_integration.hpp"
#include "team/bot_move.hpp"
#include "core/json.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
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

std::string read(const fs::path& p) {
	std::ifstream in(p, std::ios::binary);
	std::ostringstream ss;
	ss << in.rdbuf();
	return ss.str();
}

Teammate bot(std::string id, std::string engine = {}, std::string model = {}) {
	Teammate t;
	t.id = std::move(id);
	t.name = t.id;
	t.engine = std::move(engine);
	t.model = std::move(model);
	t.scope = Scope::Project;
	return t;
}

const std::vector<std::pair<std::string, std::string>> kEngines = { { "claude", "Claude Code" }, { "codex", "Codex" }, { "kiro", "Kiro" } };

void test_skills_used() {
	Teammate t = bot("reviewer-p2");
	t.instructions = "Review the MR. Load the review-criteria skill and /dominio-farmacia first; follow go-pattern.\nNot self-review-criteria.";
	const std::vector<std::string> known = { "review-criteria", "dominio-farmacia", "go-pattern", "angular-pattern", "kit:coding-pattern", "a" };
	SkillUse u = skills_used(t, known);
	CHECK(u.how == "detected");
	CHECK((u.names == std::vector<std::string>{ "dominio-farmacia", "go-pattern", "review-criteria" }));
	// a plugin's skill named by its bare name
	t.instructions = "use coding-pattern";
	u = skills_used(t, known);
	CHECK(u.names.size() == 1 && u.names[0] == "coding-pattern");
	// a plain word is a skill only where the prompt says so
	const std::vector<std::string> plain = { "review", "lint", "deploy", "commit" };
	t.instructions = "Review the code and lint it. Use the deploy skill, then `commit`.";
	u = skills_used(t, plain);
	CHECK((u.names == std::vector<std::string>{ "commit", "deploy" }));
	t.instructions = "Run /lint first.";
	CHECK(skills_used(t, plain).names == std::vector<std::string>{ "lint" });
	// declared wins
	t.skills = { "angular-pattern" };
	u = skills_used(t, known);
	CHECK(u.how == "declared" && u.names.size() == 1 && u.names[0] == "angular-pattern");
	// nothing known: asked
	Teammate none = bot("x");
	none.instructions = "do things";
	CHECK(skills_used(none, known).how.empty());
}

void test_redirects() {
	std::vector<Teammate> team = { bot("maestro", "codex"), bot("reviewer-p2", "codex", "astra"), bot("self-reviewer-p2", "codex"), bot("adversary", "claude"),
		bot("fixer") };
	team[0].orchestrator = true;
	Teammate off = bot("off", "codex");
	off.enabled = false;
	team.push_back(off);
	Teammate plug = bot("kit:lint", "kiro");
	plug.scope = Scope::Plugin;
	team.push_back(plug);
	const std::vector<Redirect> list = redirects_for(team, kEngines);
	CHECK(list.size() == 3);
	CHECK(redirect_for(list, "reviewer-p2") && redirect_for(list, "reviewer-p2")->engine_name == "Codex");
	CHECK(redirect_for(list, "odin:reviewer-p2") == redirect_for(list, "reviewer-p2"));
	CHECK(redirect_for(list, "kit:lint") && redirect_for(list, "lint"));
	CHECK(!redirect_for(list, "adversary") && !redirect_for(list, "fixer") && !redirect_for(list, "maestro") && !redirect_for(list, "off"));
	CHECK(!redirect_for(list, "reviewer")); // a prefix is no match
	// the file round trip
	const std::vector<Redirect> back = parse_redirects(redirects_json(list));
	CHECK(back.size() == 3 && back[0].id == "reviewer-p2" && back[0].model == "astra" && back[0].names.size() == 3);
	// the hook: denied with a reason naming delegate, the bot and its engine
	const std::string file = redirects_json(list);
	const std::string input = R"({"session_id":"s","hook_event_name":"PreToolUse","tool_name":"Agent","tool_input":{"subagent_type":"reviewer-p2","description":"Review","prompt":"Review MR 12"}})";
	const std::string out = redirect_hook_output(file, input, true);
	const auto j = Json::parse(out);
	CHECK(j && (*j)["hookSpecificOutput"]["permissionDecision"].as_string() == "deny");
	CHECK(j && (*j)["hookSpecificOutput"]["hookEventName"].as_string() == "PreToolUse");
	const std::string reason = j ? (*j)["hookSpecificOutput"]["permissionDecisionReason"].as_string() : std::string();
	CHECK(reason.find("delegate") != std::string::npos && reason.find("\"teammate\": \"reviewer-p2\"") != std::string::npos);
	CHECK(reason.find("Codex (astra)") != std::string::npos);
	// Task (the older name) too; another sub-agent, another tool, no editor running, garbage: no decision
	std::string task = input;
	task.replace(task.find("\"Agent\""), 7, "\"Task\"");
	CHECK(!redirect_hook_output(file, task, true).empty());
	CHECK(redirect_hook_output(file, R"({"tool_name":"Agent","tool_input":{"subagent_type":"fixer"}})", true).empty());
	CHECK(redirect_hook_output(file, R"({"tool_name":"Bash","tool_input":{"subagent_type":"reviewer-p2"}})", true).empty());
	CHECK(redirect_hook_output(file, input, false).empty());
	CHECK(redirect_hook_output(file, "not json", true).empty());
	CHECK(redirect_hook_output("", input, true).empty());
	// the relays: --agents gets a stub of that name (the user's own agent is out-ranked by the flag)
	const std::string agents = with_relays(R"({"fixer":{"description":"d","prompt":"p"},"reviewer-p2":{"description":"x","prompt":"the real one"}})", list);
	const auto a = Json::parse(agents);
	CHECK(a && (*a)["fixer"]["prompt"].as_string() == "p");
	CHECK(a && (*a)["reviewer-p2"]["prompt"].as_string().find("Do not do the task yourself") != std::string::npos);
	CHECK(a && (*a)["reviewer-p2"]["model"].as_string() == "haiku");
	CHECK(a && (*a)["self-reviewer-p2"].is_object());
	CHECK(a && !(*a)["kit:lint"].is_object()); // ':' is no --agents name
	// run on Claude Code itself (asked for, or its engine is missing): its real definition, beside the relay, so
	// a session of the bot is never the stub that only delegates; Claude Code's own call of it is redirected too
	CHECK(definition_name("reviewer-p2") == "odin-reviewer-p2" && definition_name("kit:lint") == "odin-kit-lint");
	const auto both = Json::parse(with_definitions(agents, { { "reviewer-p2", "Reviewer", "the real one", "opus", { "Read", "Grep" } }, { "kit:lint", "Lint", "lint it", "", {} } }));
	CHECK(both && (*both)["reviewer-p2"]["model"].as_string() == "haiku");
	CHECK(both && (*both)["odin-reviewer-p2"]["prompt"].as_string() == "the real one" && (*both)["odin-reviewer-p2"]["model"].as_string() == "opus" && (*both)["odin-reviewer-p2"]["tools"].size() == 2);
	CHECK(both && (*both)["odin-kit-lint"]["prompt"].as_string() == "lint it" && !(*both)["odin-kit-lint"]["model"].is_string());
	CHECK(redirect_for(list, "odin-reviewer-p2") == redirect_for(list, "reviewer-p2"));
	// a bot whose engine is not there runs on Claude Code: no redirect, no relay
	const std::vector<Redirect> now = redirects_for(team, kEngines, [](const Teammate& t) {
		return t.engine == "codex" ? std::pair<std::string, std::string>{ "claude", "opus" } : std::pair<std::string, std::string>{ t.engine, "on-" + t.engine };
	});
	CHECK(now.size() == 1 && now[0].id == "kit:lint" && now[0].model == "on-kiro");
	const std::string md = relay_markdown(list[0]);
	CHECK(md.starts_with("---\nname: reviewer-p2\n") && md.find("model: haiku") != std::string::npos && md.find("delegate") != std::string::npos);
	// where Odin cannot redirect: Kiro has an agent of its name
	const std::vector<NativeCaller> callers = { { "kiro", "Kiro", { "odin-reviewer-p2", "other" } }, { "agy", "Antigravity", { "x" } },
		{ "claude", "Claude Code", { "reviewer-p2" } } };
	const auto w = native_call_warnings(team[1], "codex", "Codex", callers);
	CHECK(w.size() == 1 && w[0].find("Called natively by Kiro") != std::string::npos);
	CHECK(native_call_warnings(team[1], "kiro", "Kiro", callers).empty()); // assigned there: it runs there
}

const char* kDoc = "# Workflow\n"
				   "\n"
				   "| agent | stage | model |\n"
				   "|---|---|---|\n"
				   "| self-reviewer-p2 | gate | opus |\n"
				   "| reviewer-p2 | review | Opus |\n"
				   "| adversary | review | opus |\n"
				   "\n"
				   "- reviewer-p2 runs on Claude Code (opus).\n"
				   "- No Codex/Astra for the adversary.\n"
				   "- Rode o reviewer-p2 no Codex quando der.\n"
				   "- Always commit with gito. See CLAUDE.md.\n";

// a bot out of the selected team (docs/plans/bot-teams.md): denied, even with no editor to delegate to
void test_benched() {
	std::vector<Teammate> team = { bot("maestro"), bot("copywriter"), bot("fixer"), bot("kit:lint") };
	team[0].orchestrator = true;
	team[3].scope = Scope::Plugin;
	const std::vector<Redirect> list = benched_for(team, { "maestro", "fixer", "kit:lint" }, "MKT");
	CHECK(list.size() == 2); // Maestro is in every team
	CHECK(redirect_for(list, "fixer") && redirect_for(list, "odin:fixer") && redirect_for(list, "lint"));
	CHECK(!redirect_for(list, "copywriter") && !redirect_for(list, "maestro"));
	const std::vector<Redirect> back = parse_redirects(redirects_json(list));
	CHECK(back.size() == 2 && back[0].team == "MKT");
	const std::string input = R"({"tool_name":"Agent","tool_input":{"subagent_type":"fixer","prompt":"fix it"}})";
	for (const bool running : { true, false }) {
		const auto j = Json::parse(redirect_hook_output(redirects_json(list), input, running));
		CHECK(j && (*j)["hookSpecificOutput"]["permissionDecision"].as_string() == "deny");
		const std::string reason = j ? (*j)["hookSpecificOutput"]["permissionDecisionReason"].as_string() : std::string();
		CHECK(reason.find("not in the team MKT") != std::string::npos && reason.find("delegate") == std::string::npos);
	}
	CHECK(benched_for(team, {}, "MKT").empty());
	// a moved bot (no team) keeps no "team" in the file
	CHECK(redirects_json(redirects_for({ bot("r", "codex") }, kEngines)).find("\"team\"") == std::string::npos);
}

void test_drift() {
	const Teammate t = bot("reviewer-p2");
	const RunNames before{ "claude", "Claude Code", "opus" }, after{ "codex", "Codex", "astra" };
	const std::vector<LineEdit> e = drift_edits(kDoc, t, before, after);
	CHECK(e.size() == 2);
	CHECK(e.size() == 2 && e[0].line == 6 && e[0].after == "| reviewer-p2 | review | astra (Codex) |");
	CHECK(e.size() == 2 && e[1].line == 9 && e[1].after == "- reviewer-p2 runs on Codex (astra).");
	const std::string updated = apply_edits(kDoc, e);
	CHECK(updated.find("| self-reviewer-p2 | gate | opus |") != std::string::npos); // another bot's line untouched
	CHECK(updated.find("| reviewer-p2 | review | astra (Codex) |") != std::string::npos);
	CHECK(updated.size() > 10 && updated.back() == '\n');
	// a line changed since: left alone
	std::string changed = kDoc;
	changed.replace(changed.find("| reviewer-p2 | review | Opus |"), 31, "| reviewer-p2 | review | sonnet |");
	CHECK(apply_edits(changed, e).find("| reviewer-p2 | review | sonnet |") != std::string::npos);
	const std::string diff = edits_diff("CLAUDE.md", e);
	CHECK(diff.starts_with("--- CLAUDE.md\n+++ CLAUDE.md\n@@ -6 +6 @@\n-| reviewer-p2 | review | Opus |\n+| reviewer-p2 | review | astra (Codex) |\n"));
	// the model only, same engine
	const auto m = drift_edits(kDoc, t, before, RunNames{ "claude", "Claude Code", "sonnet" });
	CHECK(m.size() == 2 && m[0].after == "| reviewer-p2 | review | sonnet |" && m[1].after == "- reviewer-p2 runs on Claude Code (sonnet).");
	// nothing changed, another bot
	CHECK(drift_edits(kDoc, t, before, before).empty());
	CHECK(drift_edits(kDoc, bot("fixer"), before, after).empty());
	// CRLF kept
	const std::string crlf = "| reviewer-p2 | opus |\r\nnext\r\n";
	CHECK(apply_edits(crlf, drift_edits(crlf, t, before, after)) == "| reviewer-p2 | astra (Codex) |\r\nnext\r\n");
}

void test_rules() {
	const std::vector<std::string> vocab = run_vocabulary(kEngines, { "astra", "opus" });
	const std::vector<EngineRule> rules = parse_engine_rules(kDoc, vocab);
	// "No Codex/Astra for the adversary" only: "Rode ... no Codex" is Portuguese's "in", "Always commit" names no engine
	CHECK(rules.size() == 1);
	CHECK(rules.size() == 1 && rules[0].line == 10 && rules[0].forbidden.size() == 2 && rules[0].subject.size() == 1 && rules[0].subject[0] == "adversary");
	Teammate adversary = bot("adversary");
	adversary.role = "adversarial reviewer";
	const RunNames codex{ "codex", "Codex", "gpt-6.3-astra" };
	CHECK(rule_violations(rules, adversary, codex).size() == 1);
	CHECK(rule_violations(rules, adversary, RunNames{ "claude", "Claude Code", "opus" }).empty());
	CHECK(rule_violations(rules, bot("reviewer-p2"), codex).empty()); // the case of the field report passes
	// "only" rules, Portuguese negation, no subject: every bot
	const std::string doc2 = "Reviews: only Claude Code for the reviewers.\nNunca usar Kiro.\n";
	const auto r2 = parse_engine_rules(doc2, vocab);
	CHECK(r2.size() == 2);
	CHECK(r2.size() == 2 && r2[0].required.size() == 1 && r2[0].required[0] == "claude code" && r2[1].forbidden.size() == 1 && r2[1].subject.empty());
	CHECK(rule_violations(r2, bot("reviewer-p2"), codex).size() == 1);                     // only Claude Code for reviewers
	CHECK(rule_violations(r2, bot("fixer"), codex).empty());                               // not a reviewer, not Kiro
	CHECK(rule_violations(r2, bot("fixer"), RunNames{ "kiro", "Kiro", "" }).size() == 1); // never Kiro
}

void test_runs() {
	CHECK(input_hash("a") == input_hash("a") && input_hash("a") != input_hash("b"));
	CHECK(input_title("\n  diff --git a/x b/x\n+1\n") == "diff --git a/x b/x");
	CHECK(input_title("") == "(empty sample)");
	const std::string p = test_run_prompt("You review.", { { "review-criteria", "Check X." } }, "diff");
	CHECK(p.find("TEST RUN") != std::string::npos && p.find("## Skill: review-criteria\nCheck X.") != std::string::npos && p.find("# The sample\ndiff") != std::string::npos);
	TestRun a{ "reviewer-p2", "claude", "Claude Code", "opus", "default", input_hash("s"), "s", "Opus says ok\nSTATUS: APPROVED", "", { "review-criteria" }, 100, true };
	TestRun b = a;
	b.engine = "codex";
	b.engine_name = "Codex";
	b.model = "astra";
	b.report = "Codex says no";
	b.time = 200;
	std::vector<TestRun> runs = with_run({}, a);
	runs = with_run(runs, b);
	CHECK(runs.size() == 2 && runs[0].engine == "codex"); // newest first
	const auto prev = previous_run(runs, input_hash("s"), "codex");
	CHECK(prev && prev->engine == "claude" && prev->report.starts_with("Opus says ok"));
	CHECK(!previous_run(runs, input_hash("other"), "codex"));
	b.report = "again";
	b.time = 300;
	runs = with_run(runs, b);
	CHECK(runs.size() == 2 && runs[0].report == "again"); // the same engine and input replaced
	const auto back = parse_test_runs(test_runs_json(runs));
	CHECK(back.size() == 2 && back[1].skills.size() == 1 && back[1].ok && back[1].time == 100 && back[0].model == "astra");
}

void test_bot_skills(const fs::path& tmp) {
	const fs::path claude = tmp / ".claude" / "skills", codex = tmp / ".codex" / "skills";
	write(claude / "review-criteria" / "SKILL.md", "# Review criteria\n\nCheck every public API for nulls.\n");
	write(claude / "review-criteria" / "checklist.md", "- nulls\n");
	write(claude / "go-pattern" / "SKILL.md", "---\nname: go-pattern\ndescription: Go code the house way\n---\nUse errgroup.\n");
	write(codex / "mine" / "SKILL.md", "my own\n"); // the user's own skill on Codex
	const std::vector<engine::SkillSource> sources = { { "review-criteria", claude / "review-criteria", "Claude Code" }, { "go-pattern", claude / "go-pattern", "Claude Code" },
		{ "mine", tmp / "elsewhere" / "mine", "x" } };
	const std::vector<std::string> wanted = { "review-criteria", "go-pattern", "mine", "nowhere", "project-one" };
	auto st = engine::bot_skills_status(wanted, sources, codex, { "project-one" });
	CHECK(st.skills.size() == 5);
	CHECK(st.skills[0].state == engine::SkillState::Missing && st.skills[1].state == engine::SkillState::Missing);
	CHECK(st.skills[2].state == engine::SkillState::Available); // the user's own folder
	CHECK(st.skills[3].state == engine::SkillState::Unknown);
	CHECK(st.skills[4].state == engine::SkillState::Available); // the engine has it somewhere else
	CHECK(st.available() == 2 && st.publishable() == 2);

	auto r = engine::publish_bot_skills(wanted, sources, codex, {}, { "project-one" });
	CHECK(r.ok && r.written.size() == 2 && r.unknown.size() == 1 && r.foreign.size() == 1 && r.kept.size() == 1);
	// translated: Codex's SKILL.md has name and description; the files beside it copied; stamped
	const std::string md = read(codex / "review-criteria" / "SKILL.md");
	CHECK(md.starts_with("---\nname: review-criteria\ndescription: \"Check every public API for nulls.\"\n---\n# Review criteria"));
	CHECK(read(codex / "review-criteria" / "checklist.md") == "- nulls\n");
	CHECK(read(codex / "go-pattern" / "SKILL.md") == "---\nname: go-pattern\ndescription: Go code the house way\n---\nUse errgroup.\n");
	CHECK(read(codex / "review-criteria" / engine::kBotSkillMark).find("copy-hash: ") != std::string::npos);
	CHECK(read(codex / "mine" / "SKILL.md") == "my own\n"); // never touched
	CHECK(!fs::exists(codex / "mine" / engine::kBotSkillMark));
	st = engine::bot_skills_status(wanted, sources, codex, { "project-one" });
	CHECK(st.available() == 4 && st.publishable() == 0);
	// idempotent
	r = engine::publish_bot_skills(wanted, sources, codex);
	CHECK(r.ok && r.written.empty() && r.kept.size() == 2);
	// the source changed: outdated, rewritten
	write(claude / "go-pattern" / "SKILL.md", "---\nname: go-pattern\ndescription: Go code the house way\n---\nUse errgroup. And context.\n");
	st = engine::bot_skills_status(wanted, sources, codex);
	CHECK(st.skills[1].state == engine::SkillState::Outdated);
	r = engine::publish_bot_skills(wanted, sources, codex);
	CHECK(r.written.size() == 1 && r.written[0] == "go-pattern" && read(codex / "go-pattern" / "SKILL.md").find("And context.") != std::string::npos);
	// the user edits Odin's copy: edited, never overwritten unless asked
	write(codex / "review-criteria" / "SKILL.md", "---\nname: review-criteria\ndescription: mine now\n---\nMy own rules.\n");
	write(claude / "review-criteria" / "SKILL.md", "# Review criteria\n\nChanged upstream.\n");
	st = engine::bot_skills_status(wanted, sources, codex);
	CHECK(st.skills[0].state == engine::SkillState::Edited && st.edited() == 1);
	r = engine::publish_bot_skills(wanted, sources, codex);
	CHECK(r.edited.size() == 1 && read(codex / "review-criteria" / "SKILL.md").find("My own rules.") != std::string::npos);
	r = engine::publish_bot_skills(wanted, sources, codex, { "review-criteria" });
	CHECK(r.written.size() == 1 && read(codex / "review-criteria" / "SKILL.md").find("Changed upstream.") != std::string::npos);
	// no skills folder: an error, nothing written
	r = engine::publish_bot_skills(wanted, sources, fs::path());
	CHECK(!r.ok && !r.error.empty());
}

void test_plugin_hooks() {
	const std::string hooks = panels::plugin_hooks_json("/Applications/Odin.app/Contents/MacOS/odin-editor");
	const auto j = Json::parse(hooks);
	CHECK(j.has_value());
	if (!j) return;
	const Json& pre = (*j)["hooks"]["PreToolUse"];
	CHECK(pre.is_array() && pre.size() == 2);
	CHECK(pre[0]["matcher"].as_string() == "Task|Agent");
	CHECK(pre[0]["hooks"][0]["command"].as_string() == "/Applications/Odin.app/Contents/MacOS/odin-editor --bot-redirect-hook");
	// Bash commands through the output condenser (condense/hook.hpp)
	CHECK(pre[1]["matcher"].as_string() == "Bash");
	CHECK(pre[1]["hooks"][0]["command"].as_string() == "/Applications/Odin.app/Contents/MacOS/odin-editor --condense-hook");
	CHECK((*j)["hooks"]["Stop"].is_array() && (*j)["hooks"]["SessionStart"].is_array());
	CHECK(panels::redirect_hook_command("/opt/my apps/odin-editor") == "\"/opt/my apps/odin-editor\" --bot-redirect-hook");
	CHECK(panels::condense_hook_command("/opt/my apps/odin-editor") == "\"/opt/my apps/odin-editor\" --condense-hook");
}

void test_note_ran() {
	flow::Outcome o;
	o.engine = "Codex";
	o.model = "astra";
	flow::note_ran(o, "Codex", "gpt-6.3-astra");
	CHECK(o.model == "gpt-6.3-astra" && o.note.empty()); // the same model, its full name
	flow::Outcome f;
	f.engine = "Codex";
	f.model = "astra";
	flow::note_ran(f, "Claude Code", "claude-opus-5");
	CHECK(f.engine == "Claude Code" && f.model == "claude-opus-5");
	CHECK(f.note.find("Ran on Claude Code (claude-opus-5), not Codex / astra as asked.") == 0);
	flow::Outcome u;
	u.engine = "Codex";
	flow::note_ran(u, "", "");
	CHECK(u.engine == "Codex" && u.note.empty());
}

} // namespace

int main() {
	// everything in a temporary HOME: nothing of the user's is read or written
	const fs::path tmp = fs::temp_directory_path() / ("odin-bot-move-" + std::to_string(std::rand()) + std::to_string(reinterpret_cast<uintptr_t>(&tmp) & 0xffff));
	fs::remove_all(tmp);
	fs::create_directories(tmp);
	test_skills_used();
	test_redirects();
	test_benched();
	test_drift();
	test_rules();
	test_runs();
	test_bot_skills(tmp);
	test_plugin_hooks();
	test_note_ran();
	std::error_code ec;
	fs::remove_all(tmp, ec);
	std::fprintf(stderr, "bot_move: %d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
