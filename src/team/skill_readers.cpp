// The engines whose skills Odin reads (skill_sources.hpp): the registry's side, apart so the rest is tested alone
#include "team/skill_sources.hpp"

#include "engine/engine.hpp"

namespace ed::engine {

SkillReaders skill_readers() {
	SkillReaders out;
	std::vector<std::string> ids = { "claude" };
	for (const auto& e : Registry::get().all())
		if (e->id() != "claude") ids.push_back(e->id());
	for (const std::string& id : ids) {
		auto setup = setup_of(id);
		if (setup->caps().skills) out.emplace_back(Registry::get().short_name(id), std::move(setup));
	}
	return out;
}

} // namespace ed::engine
