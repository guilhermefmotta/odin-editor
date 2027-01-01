// `odin-editor --condense-hook`: the plugin's PreToolUse hook on Bash (hook.hpp), with what it reads from
// disk: [ai] condense in editor.toml and the Bash rules of Claude Code's settings.
#include "condense/hook.hpp"
#include "condense/engines.hpp"

#include "core/brand.hpp"
#include "core/config.hpp"
#include "core/files.hpp"
#include "core/json.hpp"

#include <cstdio>
#include <cstdlib>

namespace ed::condense {

namespace {

fs::path claude_dir() {
	if (const char* dir = std::getenv("CLAUDE_CONFIG_DIR"); dir && *dir) return fs::path(dir);
	return files::home() / ".claude";
}

// the settings that hold Bash rules: the user's, each folder's from the session's up (.claude/settings.json,
// settings.local.json), the managed one
std::vector<std::string> settings_texts(const fs::path& cwd) {
	std::vector<fs::path> paths = { claude_dir() / "settings.json", claude_dir() / "settings.local.json" };
	std::error_code ec;
	for (fs::path dir = cwd; !dir.empty(); dir = dir.parent_path()) {
		paths.push_back(dir / ".claude" / "settings.json");
		paths.push_back(dir / ".claude" / "settings.local.json");
		if (dir == dir.parent_path()) break;
	}
#ifdef _WIN32
	paths.push_back("C:/Program Files/ClaudeCode/managed-settings.json");
	paths.push_back("C:/ProgramData/ClaudeCode/managed-settings.json");
#elif defined(__APPLE__)
	paths.push_back("/Library/Application Support/ClaudeCode/managed-settings.json");
#else
	paths.push_back("/etc/claude-code/managed-settings.json");
#endif
	std::vector<std::string> texts;
	for (const fs::path& p : paths) {
		std::string text;
		if (fs::is_regular_file(p, ec) && files::read(p, text)) texts.push_back(std::move(text));
	}
	return texts;
}

} // namespace

int run_hook() {
	std::string input;
	char buf[4096];
	for (size_t n; (n = std::fread(buf, 1, sizeof(buf), stdin)) > 0;) {
		input.append(buf, n);
		if (input.size() > 4u * 1024u * 1024u) return 0;
	}
	Config config;
	config.load_file(Config::user_file());
	// off in Settings, with ODIN_CONDENSE=0, or for this session (the composer's Send ▾, engines.hpp)
	const bool enabled = config.ai_condense && !off_here();
	if (!enabled) return 0;
	const auto payload = Json::parse(input);
	if (!payload) return 0;
	const std::string cwd = (*payload)["cwd"].as_string();
	const Rules rules = parse_rules(settings_texts(cwd.empty() ? fs::path() : fs::path(cwd)));
	const std::string out = hook_output(input, files::generic(files::executable_path()), true, rules);
	if (!out.empty()) std::fwrite(out.data(), 1, out.size(), stdout);
	std::fflush(stdout);
	return 0;
}

} // namespace ed::condense
