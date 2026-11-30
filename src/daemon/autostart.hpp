// The background service starts with the session of the user (and again after a crash, not after
// a stop): a LaunchAgent on macOS, a logon task of the Task Scheduler on Windows (with the
// customeditor:// link its notifications open), a systemd user unit on Linux. Installed and
// removed by the editor ("Routines: Run in the Background") or `custom_editor --daemon-install`.
//
// CUSTOM_EDITOR_AUTOSTART_DIR (tests): the file is written there and nothing is registered with
// the system (no launchctl / schtasks / systemctl).
#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace ed::autostart {

namespace fs = std::filesystem;

inline constexpr const char* kLabel = "com.custom-editor.daemon";
inline constexpr const char* kTaskName = "Custom Editor routines";
inline constexpr const char* kUnit = "custom-editor-daemon.service";
inline constexpr const char* kDirEnv = "CUSTOM_EDITOR_AUTOSTART_DIR";

// ---- the files (pure) ----
// macOS: RunAtLoad, KeepAlive only after a crash (a clean exit, `--daemon-stop`, stays stopped)
std::string launch_agent_plist(const std::string& exe, const std::string& log);
// Linux: a user unit, Restart=on-failure
std::string systemd_unit(const std::string& exe);
// Windows: schtasks /Create at logon
std::vector<std::string> schtasks_create(const std::string& exe);

// where the file goes (the override folder when set)
fs::path file_path();
// true when the override folder is set (tests: nothing is registered)
bool dry_run();

struct Status {
	bool installed = false; // the file / task is there
	std::string where;      // its path, or the task's name
	std::string detail;     // what the system says
};

// writes and registers it, then starts the service; false with `error`
bool install(const std::string& exe, std::string& error);
// stops and removes it; false with `error`
bool uninstall(std::string& error);
Status status();

} // namespace ed::autostart
