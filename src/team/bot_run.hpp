// Where a bot runs and with which model: the one resolver every place that starts a bot asks (a session,
// a background run, a delegation, the queue, a routine, the daemon).
//
//   the engine   the one asked for, else the workflow stage's, else the bot's `engine:`, else the session's,
//                else the default one. `engine:` is a preference: an engine that is missing, signed out or (the
//                bot's own preference) not one of those the user picked gives way to the session's engine, else
//                the default one, with one short line saying so. It never fails a run while another engine works
//   the model    the one asked for, else the bot's `models:` entry of the engine it runs on, else its `model:`
//                when that belongs to the engine, else the engine's default (""). Never another engine's model id
//
// Pure (tests/unit_bot_run.cpp): what is installed, signed in and listed comes in as RunFacts
// (engine/run_facts.hpp fills them from the engine registry).
#pragma once

#include "team/teammate.hpp"
#include "team/workflow.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ed::team {

// an engine as a run sees it
struct EngineFact {
	std::string id, name;            // "codex", "Codex"
	bool installed = true;
	bool signed_in = true;           // true when it cannot be told
	std::vector<std::string> models; // its models' values, names and resolved ids, as listed ({} not known)
	bool usable() const { return installed && signed_in; }
};

struct RunFacts {
	std::vector<EngineFact> engines;
	std::string default_engine;      // the registry's default id
	std::vector<std::string> picked; // the engines the user wants to use (the setup's first step); {} every one
	const EngineFact* find(std::string_view id) const;
	bool usable(std::string_view id) const;
	// one of the engines the user works with (every one while none is picked)
	bool is_picked(std::string_view id) const;
	std::string name_of(std::string_view id) const;
};

// `model` is one of `engine`'s, as far as can be told: listed by it; else of the engine that owns it
// (`owner`: the engine it was written for, "" not said), its family ("opus" Claude Code's, "gpt-..." Codex's),
// else the default engine's
bool model_belongs(std::string_view model, std::string_view engine, std::string_view owner, const RunFacts& facts);

// the model bot `t` uses on `engine` ("" the engine's default): `given`, else models[engine], else `model`
// when it belongs there
std::string model_on(const Teammate& t, std::string_view engine, const RunFacts& facts, std::string_view given = {});

struct RunPlan {
	std::string engine, model;  // the engine is never "" while the facts name a default
	bool given_model = false;   // the model was asked for with the run (not the bot's own setting)
	std::string wanted;         // the engine it would have run on ("" it runs there)
	std::string note;           // "Codex is not installed: Revi runs on Claude." ("" nothing to say)
};
// `given`: asked for with the run; `stage`: the workflow stage's (stage_override); `session_engine`: the
// engine of the session that starts it ("" none: the default one)
RunPlan plan_run(const Teammate& t, const RunOn& given, const std::optional<RunOn>& stage, std::string_view session_engine, const RunFacts& facts);

// ---- the settings ----
// the `models:` entry of `engine` ("" none)
std::string models_entry(const Teammate& t, std::string_view engine);
// sets bot `t`'s model on `engine` ("" its default): `models:`, and the old `model:` in step when it speaks
// of that engine, so older readers (Claude Code's own agent files) see the same
void set_model_on(Teammate& t, const std::string& engine, const std::string& model, const RunFacts& facts);
// the bot prefers `engine` from now on ("" the session's); the model it had stays with the engine it was for
void set_preferred_engine(Teammate& t, const std::string& engine, const RunFacts& facts);

} // namespace ed::team
