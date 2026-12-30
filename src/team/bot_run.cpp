// Where a bot runs and with which model (bot_run.hpp)
#include "team/bot_run.hpp"

#include <algorithm>
#include <cctype>
#include <format>

namespace ed::team {

namespace {

std::string lower(std::string_view s) {
	std::string out(s);
	std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	return out;
}

bool lists(const EngineFact& e, const std::string& model) {
	return std::any_of(e.models.begin(), e.models.end(), [&](const std::string& m) { return lower(m) == model; });
}

// the engines whose models are named like this ({} the name says nothing: "astra", "anthropic/claude-opus")
std::vector<std::string_view> family(const std::string& model) {
	if (model.find('/') != std::string::npos) return {};
	for (const char* word : { "claude", "opus", "sonnet", "haiku", "fable" })
		if (model.starts_with(word)) return { "claude" };
	if (model.starts_with("gpt-") || model.find("codex") != std::string::npos) return { "codex" };
	if (model.starts_with("gemini")) return { "agy", "gemini" };
	return {};
}

// "default": the engine's own default, written out
bool is_default(std::string_view model) { return model.empty() || lower(model) == "default"; }

std::string owner_of(const Teammate& t) { return !t.engine.empty() ? t.engine : t.origin; }

} // namespace

const EngineFact* RunFacts::find(std::string_view id) const {
	const auto it = std::find_if(engines.begin(), engines.end(), [&](const EngineFact& e) { return e.id == id; });
	return it == engines.end() ? nullptr : &*it;
}

bool RunFacts::usable(std::string_view id) const {
	const EngineFact* e = find(id);
	return e && e->usable();
}

bool RunFacts::is_picked(std::string_view id) const { return picked.empty() || std::find(picked.begin(), picked.end(), id) != picked.end(); }

std::string RunFacts::name_of(std::string_view id) const {
	const EngineFact* e = find(id);
	return e && !e->name.empty() ? e->name : std::string(id);
}

bool model_belongs(std::string_view model, std::string_view engine, std::string_view owner, const RunFacts& facts) {
	const std::string m = lower(model);
	if (m.empty()) return false;
	const EngineFact* here = facts.find(engine);
	if (here && lists(*here, m)) return true;
	const auto kin = family(m);
	const bool kin_here = std::find(kin.begin(), kin.end(), engine) != kin.end();
	const bool listed_elsewhere = std::any_of(facts.engines.begin(), facts.engines.end(), [&](const EngineFact& e) { return e.id != engine && lists(e, m); });
	// written for an engine: that one's, unless the id is plainly another's (an opus left on a Codex bot)
	if (!owner.empty()) return owner == engine && !listed_elsewhere && (kin.empty() || kin_here || !facts.find(engine));
	if (listed_elsewhere) return false;
	if (!kin.empty()) return kin_here;
	return engine == facts.default_engine;
}

std::string models_entry(const Teammate& t, std::string_view engine) {
	for (const auto& [id, model] : t.models)
		if (id == engine) return model;
	return {};
}

std::string model_on(const Teammate& t, std::string_view engine, const RunFacts& facts, std::string_view given) {
	if (!given.empty()) return is_default(given) ? std::string() : std::string(given);
	if (const std::string own = models_entry(t, engine); !own.empty()) return is_default(own) ? std::string() : own;
	if (is_default(t.model)) return {};
	// the same id set for another engine is that engine's
	const std::string m = lower(t.model);
	const EngineFact* here = facts.find(engine);
	const bool set_elsewhere = std::any_of(t.models.begin(), t.models.end(), [&](const auto& e) { return e.first != engine && lower(e.second) == m; });
	if (set_elsewhere && owner_of(t) != engine && !(here && lists(*here, m))) return {};
	return model_belongs(t.model, engine, owner_of(t), facts) ? t.model : std::string();
}

RunPlan plan_run(const Teammate& t, const RunOn& given, const std::optional<RunOn>& stage, std::string_view session_engine, const RunFacts& facts) {
	RunPlan p;
	std::string wanted = given.engine;
	if (wanted.empty() && stage) wanted = stage->engine;
	const bool own = wanted.empty() && !t.engine.empty(); // the bot's own preference
	if (own) wanted = t.engine;
	const std::string session(session_engine.empty() ? facts.default_engine : session_engine);
	p.engine = wanted.empty() ? session : wanted;
	const bool allowed = !own || facts.is_picked(wanted) || wanted == session;
	if (!facts.usable(p.engine) || !allowed) {
		// the session's engine, else the default one, else any the user works with
		std::string other;
		for (const std::string& id : { session, facts.default_engine }) {
			if (other.empty() && id != p.engine && facts.usable(id)) other = id;
		}
		for (const EngineFact& e : facts.engines) {
			if (other.empty() && e.id != p.engine && e.usable() && facts.is_picked(e.id)) other = e.id;
		}
		if (!other.empty()) {
			const EngineFact* e = facts.find(p.engine);
			const std::string why = !e ? "is not one of Odin's engines" : !e->installed ? "is not installed" : !e->signed_in ? "is not signed in" : "is not one of your engines";
			p.wanted = p.engine;
			p.engine = other;
			p.note = std::format("{} {}: {} runs on {}.", facts.name_of(p.wanted), why, t.name.empty() ? t.id : t.name, facts.name_of(other));
		}
	}
	// a model asked for is the engine's it was asked for: it stays behind when the run moves, or when the
	// stage that names it was overruled by another engine
	const bool moved = !p.wanted.empty();
	if (!given.model.empty() && (!moved || model_belongs(given.model, p.engine, p.wanted, facts))) {
		p.model = model_on(t, p.engine, facts, given.model);
		p.given_model = !p.model.empty();
	} else if (stage && !stage->model.empty()) {
		const std::string for_engine = !stage->engine.empty() ? stage->engine : !t.engine.empty() ? t.engine : session;
		if (for_engine == p.engine || model_belongs(stage->model, p.engine, for_engine, facts)) p.model = model_on(t, p.engine, facts, stage->model);
		else p.model = model_on(t, p.engine, facts);
	} else p.model = model_on(t, p.engine, facts);
	return p;
}

void set_model_on(Teammate& t, const std::string& engine, const std::string& model, const RunFacts& facts) {
	if (engine.empty()) return;
	// the old `model:` speaks of this engine: the bot's own, else (none) the one its id belongs to
	const std::string own = owner_of(t);
	const bool speaks = !own.empty() ? own == engine : t.model.empty() ? engine == "claude" : model_belongs(t.model, engine, {}, facts);
	std::erase_if(t.models, [&](const auto& e) { return e.first == engine; });
	if (!is_default(model)) t.models.emplace_back(engine, model);
	if (speaks) t.model = is_default(model) ? std::string() : model;
	// the default asked for, a model still said for it (the file's own, not changed here): written out
	if (is_default(model) && !model_on(t, engine, facts).empty()) t.models.emplace_back(engine, "default");
}

void set_preferred_engine(Teammate& t, const std::string& engine, const RunFacts& facts) {
	if (engine == t.engine) return;
	// what `model` was for, kept as that engine's entry
	if (!is_default(t.model)) {
		std::string for_engine = owner_of(t);
		if (for_engine.empty()) {
			for (const EngineFact& e : facts.engines)
				if (for_engine.empty() && model_belongs(t.model, e.id, {}, facts)) for_engine = e.id;
		}
		if (!for_engine.empty() && models_entry(t, for_engine).empty()) t.models.emplace_back(for_engine, t.model);
	}
	t.engine = engine;
	// `model` follows the new engine: what is set for it
	const std::string now = !engine.empty() ? engine : !t.origin.empty() ? t.origin : std::string("claude");
	t.model = models_entry(t, now);
	if (is_default(t.model)) t.model.clear();
}

} // namespace ed::team
