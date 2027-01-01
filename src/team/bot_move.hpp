// Bots that really move between engines (docs/plans/multitasking.md, M10). Pure code (unit tested in
// tests/unit_bot_move.cpp): no widgets, no engine run.
//
//  1. Skills follow the bot: which skills a bot uses (its `skills:`, else the known skills its prompt
//     names). engine/bot_skills publishes them into the engine's skills folder.
//  2. The orchestrator's own sub-agent calls: a bot assigned to another engine than Claude Code is a
//     "redirect". Odin's Claude Code plugin has a PreToolUse hook on Task / Agent (`odin-editor
//     --bot-redirect-hook`) that denies the native call for it, with a reason telling the model to call
//     Odin's `delegate` tool with the same prompt; the sessions Odin starts also get a relay agent of
//     that name in their --agents file (the CLI flag wins over the user's and the project's agents): a
//     stub whose only job is to delegate through Odin.
//  3. Workflow docs drift: lines of the workflow file (CLAUDE.md...) that name a bot with an engine /
//     model are offered an update (a diff the user applies, never silently); rules that restrict engines
//     ("no Codex/Astra for the adversary") are parsed and a change against one warns with the line.
//  4. Test runs: a bot's report on a sample input, kept per engine, shown next to the previous engine's.
#pragma once

#include "team/teammate.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ed::team {

// ---------------------------------------------------------------- 1. the skills a bot uses

struct SkillUse {
	std::vector<std::string> names;
	// "declared" (its `skills:`), "detected" (named in its prompt / description), "" none known (asked)
	std::string how;
};
// its declared skills, else the ones of `known` (every engine's skills' names) its instructions or
// description name as a word ("review-criteria", "/review-criteria", "skill review-criteria")
SkillUse skills_used(const Teammate& t, const std::vector<std::string>& known);

// ---------------------------------------------------------------- 2. redirects

struct Redirect {
	std::string id, name;         // the bot
	std::vector<std::string> names; // what Claude Code calls it by (subagent_type): "reviewer-p2", "odin:reviewer-p2"
	std::string engine, engine_name, model; // where it runs in Odin
	std::string team; // not "": the bot is out of this team, selected in Odin (docs/plans/bot-teams.md): denied, no delegation
};
// the bots Claude Code must not run as its own sub-agents: enabled, not the orchestrator, assigned to an
// engine other than Claude Code (its own `engine:` or Odin's override, already in Teammate::engine)
// `engine_names`: each engine's id and short name ("codex", "Codex"); `runs_on`: the engine and model a run of
// it from Claude Code gets now (team/bot_run.hpp): a bot whose engine is missing runs on Claude Code, no redirect
std::vector<Redirect> redirects_for(const std::vector<Teammate>& team, const std::vector<std::pair<std::string, std::string>>& engine_names,
	const std::function<std::pair<std::string, std::string>(const Teammate&)>& runs_on = {});
// the bots out of the selected team (`benched`: their ids), named `team_name` in the reason: a native call of one
// is denied, with no delegation (the team does not have it)
std::vector<Redirect> benched_for(const std::vector<Teammate>& team, const std::set<std::string>& benched, std::string_view team_name);
std::string redirects_json(const std::vector<Redirect>& list);
std::vector<Redirect> parse_redirects(std::string_view json);
// the redirect a Task / Agent call's subagent_type hits (nullptr none)
const Redirect* redirect_for(const std::vector<Redirect>& list, std::string_view subagent_type);
// what the model is told when its native call is denied: the bot runs on <engine>; call delegate with
// teammate and the same task
std::string redirect_reason(const Redirect& r);
// The hook: `input` is the PreToolUse payload Claude Code sends on stdin. For a Task / Agent call whose
// subagent_type is redirected (and an editor runs to take the delegation), the JSON that denies it with
// the reason; "" lets the call go on (no decision).
std::string redirect_hook_output(std::string_view redirects, std::string_view input, bool editor_running);
// The relay agent (the fallback, when the hook is not there): a cheap stub whose only job is to call
// Odin's delegate with the task it was given and return the report as is
std::string relay_prompt(const Redirect& r);
// the --agents JSON with a relay for each redirect (an entry of that name replaced)
std::string with_relays(std::string_view agents_json, const std::vector<Redirect>& list);
// the relay as a Markdown agent file (the plugin's agents/<id>.md)
std::string relay_markdown(const Redirect& r);
// The real definition of a bot that has a relay in the --agents file, beside it as "odin-<id>"
// (definition_name): what a session of the bot on Claude Code itself runs as, when the user asked for Claude
// Code or its own engine is not there. `agents_json` with the entries added
std::string definition_name(std::string_view bot_id);
struct BotDefinition {
	std::string id, name, prompt, model;
	std::vector<std::string> tools;
};
std::string with_definitions(std::string_view agents_json, const std::vector<BotDefinition>& bots);

// where Odin cannot redirect a native call: an engine that orchestrates with sub-agents of its own and has
// an agent of the bot's name (Kiro, Antigravity) while the bot is assigned elsewhere
struct NativeCaller {
	std::string engine, engine_name;
	std::vector<std::string> agents; // its own agents' names
};
// "Kiro calls it natively: it runs there, not on Codex" for each such engine ("" none)
std::vector<std::string> native_call_warnings(const Teammate& t, const std::string& assigned_engine, const std::string& assigned_name,
	const std::vector<NativeCaller>& callers);

// ---------------------------------------------------------------- 3. workflow docs

// how a bot's engine / model reads in a document: the engine's names ("Claude Code", "claude") and the model
struct RunNames {
	std::string engine, engine_name, model;
};
// words that name an engine or a model in a workflow file (the engines' ids and names, the models known)
std::vector<std::string> run_vocabulary(const std::vector<std::pair<std::string, std::string>>& engines, const std::vector<std::string>& models);

struct LineEdit {
	size_t line = 0; // 1-based
	std::string before, after;
};
// the lines of `doc` that name the bot (its id or name, as a word) and its engine / model as it was
// (`before`), each rewritten for `after`: the model and the engine's name replaced where they are written
std::vector<LineEdit> drift_edits(std::string_view doc, const Teammate& t, const RunNames& before, const RunNames& after);
// `doc` with the edits applied (a line that changed since is left as it is)
std::string apply_edits(std::string_view doc, const std::vector<LineEdit>& edits);
// a unified-style diff of the edits ("--- path", "+++ path", "@@ -12 +12 @@", "-old", "+new")
std::string edits_diff(const std::string& path, const std::vector<LineEdit>& edits);

struct EngineRule {
	size_t line = 0;
	std::string text;                     // the line as written
	std::vector<std::string> forbidden;   // engines / models it rules out
	std::vector<std::string> required;    // the only ones it allows ("only Claude for ...")
	std::vector<std::string> subject;     // who it is for ("adversary"); empty: every bot
};
// the lines that restrict engines: a negation ("no", "never", "don't", "não", "nunca", "sem") or an
// "only"/"always" with engine / model words of `vocabulary`
std::vector<EngineRule> parse_engine_rules(std::string_view doc, const std::vector<std::string>& vocabulary);
// the rule is about this bot (no subject, or a subject word in its id / name / role)
bool rule_applies(const EngineRule& rule, const Teammate& t);
// the rules a run of the bot on `run` breaks
std::vector<EngineRule> rule_violations(const std::vector<EngineRule>& rules, const Teammate& t, const RunNames& run);

// ---------------------------------------------------------------- 4. test runs

struct TestRun {
	std::string bot, engine, engine_name, model, effort;
	std::string input_hash, input_title; // the sample (its hash: the same input on another engine)
	std::string report, error;
	std::vector<std::string> skills; // the skills it was given (available on that engine)
	int64_t time = 0;                // seconds since the epoch
	bool ok = false;
};
std::string input_hash(std::string_view input);
// the sample's first line, shortened ("diff --git a/x b/x")
std::string input_title(std::string_view input);
// what the engine is asked: the bot's prompt, the skills it has there (name: text), the sample
std::string test_run_prompt(std::string_view bot_prompt, const std::vector<std::pair<std::string, std::string>>& skills, std::string_view input);
std::string test_runs_json(const std::vector<TestRun>& runs);
std::vector<TestRun> parse_test_runs(std::string_view json);
// the newest run of the same input on another engine than `engine` (the one to compare with), nullopt none
std::optional<TestRun> previous_run(const std::vector<TestRun>& runs, std::string_view input_hash, std::string_view engine);
// the list with `run` added (the same engine and input replaced), at most `keep` kept (newest)
std::vector<TestRun> with_run(std::vector<TestRun> runs, TestRun run, size_t keep = 20);

} // namespace ed::team
