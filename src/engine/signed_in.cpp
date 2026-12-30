// Whether an engine is signed in, from its files and variables (run_facts.hpp)
#include "engine/run_facts.hpp"

#include <fstream>
#include <sstream>

namespace ed::engine {

bool signed_in(const EngineProfile& p, const fs::path& home, const std::function<bool(const std::string&)>& has_env, const std::string& codex_home) {
	if (p.credential_files.empty() && p.credential_env.empty()) return true;
	if (p.id == "opencode") return true; // its free models need no account
	for (const std::string& v : p.credential_env)
		if (has_env && has_env(v)) return true;
	std::error_code ec;
	for (const std::string& f : p.credential_files)
		if (!home.empty() && fs::exists(home / f, ec)) return true;
	if (p.id == "codex") {
		const fs::path dir = codex_home.empty() ? home / ".codex" : fs::path(codex_home);
		if (fs::exists(dir / "auth.json", ec)) return true;
		std::ifstream in(dir / "config.toml", std::ios::binary);
		std::ostringstream text;
		if (in) text << in.rdbuf();
		const std::string config = text.str();
		if (config.find("cli_auth_credentials_store") != std::string::npos || config.find("model_provider") != std::string::npos) return true;
	}
	return false;
}

} // namespace ed::engine
