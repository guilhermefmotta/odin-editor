// The condenser beyond Claude Code's plugin (hook.hpp): a session that turned it off from the composer, and
// the hooks of the other engines that can rewrite a shell command before it runs.
//
// A session off: its key in <config>/condense/off-sessions (one a line). The hook and `--condense` read the
// key from ODIN_SESSION (the editor gives it to every engine it starts; a lane's "<key>#<engine>" counts as
// its session's), so the composer's switch takes effect with the next command, no restart.
//
// Engines: Codex ($CODEX_HOME or ~/.codex/hooks.json, PreToolUse on Bash) and Gemini CLI
// (~/.gemini/settings.json, BeforeTool on run_shell_command) get the same `odin-editor --condense-hook` while
// [ai] condense is on, only when their folder exists (the engine is installed); it is taken out when it
// goes off. The user's own hooks and settings are kept; a file that does not parse is left alone.
// Codex runs a hook only once the user trusts it (its /hooks): until then nothing changes there.
// Kiro, OpenCode and Antigravity have no hook that rewrites a command: their output is not condensed.
#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace ed::condense {

namespace fs = std::filesystem;

fs::path off_sessions_file(); // <config>/condense/off-sessions
// `key` (a session's, or a lane's "<key>#<engine>") is in `list` (the file's text)
bool listed_off(std::string_view list, std::string_view key);
bool session_off(std::string_view key);
void set_session_off(std::string_view key, bool off);
// this process runs for a session that turned condensing off (ODIN_SESSION), or ODIN_CONDENSE=0
bool off_here();

// the engine's file with Odin's hook in it (`enabled`) or out of it; "" when nothing changes or `text`
// does not parse. `text` "" : a file not there yet.
std::string codex_hooks(std::string_view text, std::string_view hook_command, bool enabled);
std::string gemini_settings(std::string_view text, std::string_view hook_command, bool enabled);

// both engines' files brought in line with [ai] condense (`home`: the user's home folder)
void sync_engine_hooks(const fs::path& home, std::string_view hook_command, bool enabled);

} // namespace ed::condense
