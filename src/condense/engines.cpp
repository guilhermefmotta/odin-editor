// The condenser's per-session switch and the other engines' hooks (engines.hpp).
#include "condense/engines.hpp"

#include "core/brand.hpp"
#include "core/files.hpp"
#include "core/ipc.hpp"
#include "core/json.hpp"

#include <cstdlib>
#include <optional>

namespace ed::condense {

namespace {

std::string_view session_part(std::string_view key) {
	const size_t hash = key.find('#');
	return hash == std::string_view::npos ? key : key.substr(0, hash);
}

std::string_view trimmed(std::string_view s) {
	while (!s.empty() && (s.back() == '\r' || s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
	while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
	return s;
}

// a JSON text indented two spaces (the engines' files stay readable by their users)
void pretty(const Json& v, std::string& out, int depth) {
	const std::string pad(static_cast<size_t>(depth + 1) * 2, ' '), end_pad(static_cast<size_t>(depth) * 2, ' ');
	if (v.is_object() && v.size() > 0) {
		out += "{\n";
		bool first = true;
		for (const auto& [k, m] : v.members()) {
			if (!first) out += ",\n";
			first = false;
			out += pad + Json::quote(k) + ": ";
			pretty(m, out, depth + 1);
		}
		out += "\n" + end_pad + "}";
	} else if (v.is_array() && v.size() > 0) {
		out += "[\n";
		bool first = true;
		for (const Json& m : v.items()) {
			if (!first) out += ",\n";
			first = false;
			out += pad;
			pretty(m, out, depth + 1);
		}
		out += "\n" + end_pad + "]";
	} else {
		v.dump_to(out);
	}
}

std::string pretty(const Json& v) {
	std::string out;
	pretty(v, out, 0);
	return out + "\n";
}

// a matcher group that runs Odin's condenser hook
bool is_ours(const Json& group) {
	for (const Json& h : group["hooks"].items())
		if (h["command"].as_string().find("--condense-hook") != std::string::npos) return true;
	return false;
}

// `event` of root["hooks"] with Odin's group out, and in again when `enabled`; "" nothing changes
std::string with_hook(std::string_view text, const char* event, Json group, bool enabled) {
	Json root = Json::object();
	if (!trimmed(text).empty()) {
		const auto parsed = Json::parse(text);
		if (!parsed || !parsed->is_object()) return {};
		root = *parsed;
	}
	const Json& hooks = root["hooks"];
	if (!hooks.is_null() && !hooks.is_object()) return {};
	const Json& list = hooks[event];
	if (!list.is_null() && !list.is_array()) return {};
	Json kept = Json::array();
	bool had = false, same = false;
	for (const Json& g : list.items()) {
		if (is_ours(g)) {
			had = true;
			if (enabled && g.dump() == group.dump()) same = true;
			continue;
		}
		kept.push(g);
	}
	if (enabled ? (had && same && list.size() == kept.size() + 1) : !had) return {};
	if (enabled) kept.push(std::move(group));
	// the rebuilt "hooks" object, its members in their order; an emptied event (and "hooks") taken out
	Json new_hooks = Json::object();
	bool placed = false;
	for (const auto& [k, m] : hooks.members()) {
		if (k == event) {
			placed = true;
			if (kept.size() > 0) new_hooks.set(k, kept);
		} else {
			new_hooks.set(k, m);
		}
	}
	if (!placed && kept.size() > 0) new_hooks.set(event, kept);
	Json out = Json::object();
	bool hooks_placed = false;
	for (const auto& [k, m] : root.members()) {
		if (k == "hooks") {
			hooks_placed = true;
			if (new_hooks.size() > 0) out.set(k, new_hooks);
		} else {
			out.set(k, m);
		}
	}
	if (!hooks_placed && new_hooks.size() > 0) out.set("hooks", new_hooks);
	return pretty(out);
}

void sync_one(const fs::path& dir, const fs::path& file, std::string (*edit)(std::string_view, std::string_view, bool), std::string_view command,
	bool enabled) {
	std::error_code ec;
	if (!fs::is_directory(dir, ec)) return; // the engine is not installed
	std::string text;
	const bool exists = fs::is_regular_file(file, ec);
	if (exists && !files::read(file, text)) return;
	if (!exists && !enabled) return;
	const std::string next = edit(text, command, enabled);
	if (next.empty()) return;
	files::write(file, next);
}

} // namespace

fs::path off_sessions_file() { return files::config_dir() / "condense" / "off-sessions"; }

bool listed_off(std::string_view list, std::string_view key) {
	const std::string_view want = session_part(trimmed(key));
	if (want.empty()) return false;
	while (!list.empty()) {
		const size_t nl = list.find('\n');
		const std::string_view line = trimmed(list.substr(0, nl));
		if (line == want) return true;
		if (nl == std::string_view::npos) break;
		list.remove_prefix(nl + 1);
	}
	return false;
}

bool session_off(std::string_view key) {
	std::string text;
	std::error_code ec;
	const fs::path file = off_sessions_file();
	if (!fs::is_regular_file(file, ec) || !files::read(file, text)) return false;
	return listed_off(text, key);
}

void set_session_off(std::string_view key, bool off) {
	const std::string_view want = session_part(trimmed(key));
	if (want.empty()) return;
	const fs::path file = off_sessions_file();
	std::string text;
	std::error_code ec;
	if (fs::is_regular_file(file, ec)) files::read(file, text);
	if (listed_off(text, want) == off) return;
	std::string out;
	std::string_view rest = text;
	while (!rest.empty()) {
		const size_t nl = rest.find('\n');
		const std::string_view line = trimmed(rest.substr(0, nl));
		if (!line.empty() && line != want) out.append(line).push_back('\n');
		if (nl == std::string_view::npos) break;
		rest.remove_prefix(nl + 1);
	}
	if (off) out.append(want).push_back('\n');
	fs::create_directories(file.parent_path(), ec);
	files::write(file, out);
}

bool off_here() {
	if (const char* off = brand::env("CONDENSE"); off && std::string_view(off) == "0") return true;
	const char* key = brand::env(ipc::kSessionName);
	return key && *key && session_off(key);
}

std::string codex_hooks(std::string_view text, std::string_view hook_command, bool enabled) {
	Json group = Json::object({ { "matcher", "^Bash$" },
		{ "hooks", Json::array({ Json::object({ { "type", "command" }, { "command", Json(hook_command) }, { "timeout", 10 },
					   { "statusMessage", "Odin: condensing the command's output" } }) }) } });
	return with_hook(text, "PreToolUse", std::move(group), enabled);
}

std::string gemini_settings(std::string_view text, std::string_view hook_command, bool enabled) {
	Json group = Json::object({ { "matcher", "run_shell_command" },
		{ "hooks", Json::array({ Json::object({ { "name", "odin-condense" }, { "type", "command" }, { "command", Json(hook_command) },
					   { "timeout", 10000 }, { "description", "Odin: condenses the command's output (the same command and exit code)" } }) }) } });
	return with_hook(text, "BeforeTool", std::move(group), enabled);
}

void sync_engine_hooks(const fs::path& home, std::string_view hook_command, bool enabled) {
	const char* codex_home = std::getenv("CODEX_HOME");
	const fs::path codex = codex_home && *codex_home ? fs::path(codex_home) : home / ".codex";
	sync_one(codex, codex / "hooks.json", &codex_hooks, hook_command, enabled);
	const fs::path gemini = home / ".gemini";
	sync_one(gemini, gemini / "settings.json", &gemini_settings, hook_command, enabled);
}

} // namespace ed::condense
