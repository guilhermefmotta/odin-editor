// The engine registry as a bot's run sees it (run_facts.hpp)
#include "engine/run_facts.hpp"

#include "core/files.hpp"
#include "engine/engine.hpp"

#include <cstdlib>

namespace ed::engine {

team::RunFacts run_facts(const std::vector<std::string>& picked, const std::function<std::vector<std::string>(const std::string& engine)>& models_of) {
	Registry& registry = Registry::get();
	team::RunFacts f;
	f.default_engine = registry.engine().id();
	f.picked = picked;
	const auto has_env = [](const std::string& name) {
		const char* v = std::getenv(name.c_str());
		return v && *v;
	};
	const char* codex_home = std::getenv("CODEX_HOME");
	for (const auto& e : registry.all()) {
		team::EngineFact fact;
		fact.id = e->id();
		fact.name = registry.short_name(e->id());
		fact.installed = e->available();
		if (const EngineProfile* p = e->profile_of()) {
			fact.signed_in = signed_in(*p, files::home(), has_env, codex_home ? codex_home : "");
			for (const auto& [value, label] : p->model_aliases) {
				fact.models.push_back(value);
				fact.models.push_back(label);
			}
			fact.models.insert(fact.models.end(), p->models.begin(), p->models.end());
			if (!p->model.empty()) fact.models.push_back(p->model);
		}
		if (models_of) {
			for (std::string& m : models_of(e->id())) fact.models.push_back(std::move(m));
		}
		f.engines.push_back(std::move(fact));
	}
	return f;
}

} // namespace ed::engine
