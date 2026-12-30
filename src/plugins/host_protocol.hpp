// The plugin host protocol (docs/plans/plugins.md G3), the part both sides share: the JSON-RPC 2.0
// messages, which permission each host-to-editor method needs, the checks of a path or a URL
// against what was granted, the grants in <config>/plugins/state.json and the host's restart
// policy. Pure code (no Raven, no editor): compiled into odin-editor (src/plugins/host_client, the
// authority) and into odin-plugin-host (src/plugin_host, which checks the same table first so a
// denied call never leaves the host).
//
// Framing: one JSON document per line, both ways (as src/core/ipc). Every host-to-editor request
// or notification carries "plugin": "<id>" in its params (the editor checks that plugin's grants).
#pragma once

#include "core/json.hpp"

#include <chrono>
#include <deque>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ed::plugins {

namespace fs = std::filesystem;

// the plugin API version this host speaks (manifest `odin = "^1"`)
inline constexpr int kHostApiVersion = 1;

// ---- JSON-RPC 2.0 ----
Json rpc_request(long long id, std::string_view method, Json params);
Json rpc_notification(std::string_view method, Json params);
Json rpc_result(const Json& id, Json result);
// codes: -32601 unknown method, -32602 bad params, -32000 a plugin / handler error, -32001 permission denied
Json rpc_error(const Json& id, int code, std::string_view message);
inline constexpr int kErrUnknownMethod = -32601;
inline constexpr int kErrBadParams = -32602;
inline constexpr int kErrFailed = -32000;
inline constexpr int kErrDenied = -32001;

// the host's exit code after its watchdog named a hung plugin (plugin.failed was sent): the editor
// starts it again without that plugin and does not count a crash
inline constexpr int kExitPluginHung = 70;

// ---- methods and permissions ----
enum class Need {
	None,       // anything a plugin may do (log, its own commands, status items, toasts...)
	Fs,         // a path: fs:workspace inside the workspace's folders, fs:any anywhere
	FsWrite,    // the same, written
	Process,    // process:spawn
	Network,    // network:<host> for the URL's host
	Secrets,    // secrets
	AiSessions, // ai:sessions
	Commands,   // a command of the plugin's own; any other one: commands
	Unknown,    // not a method of the protocol: refused
};
struct MethodInfo {
	std::string_view method;
	Need need = Need::None;
	bool waits = true; // false: sent as a notification, the Lua call does not wait for an answer
};
// the host-to-editor methods of G3 (and log.write)
const std::vector<MethodInfo>& host_methods();
const MethodInfo* find_method(std::string_view method);

// the permission a plugin may declare: fs:workspace, fs:any, process:spawn, network:<host> (a
// host, "*.example.com" or "*"), ai:sessions, commands, secrets, native
bool valid_permission(std::string_view permission);
bool has(const std::vector<std::string>& granted, std::string_view permission);

// where a plugin's paths resolve and what they may reach
struct PathScope {
	std::vector<fs::path> roots; // the workspace's folders (absolute); a relative path is under the first
	fs::path plugin_dir;         // the plugin's own folder (always readable)
};
// a path given by a plugin made absolute and normal ("a/../b" folded); nullopt when empty
std::optional<fs::path> resolve_path(std::string_view path, const PathScope& scope);
// "" when allowed, else why not ("permission fs:workspace needed", "outside the workspace")
std::string check_path(std::string_view path, const PathScope& scope, const std::vector<std::string>& granted, bool write);
// the host of an http(s) URL ("api.github.com"), "" when it is not one
std::string url_host(std::string_view url);
std::string check_url(std::string_view url, const std::vector<std::string>& granted);

// The whole check of one request: "" when the plugin may make it, else the reason (params["plugin"]:
// who asks). The host calls
// it without a scope (paths and URLs are then checked for the permission only); the editor with one.
std::string check_request(std::string_view method, const Json& params, const std::vector<std::string>& granted, const PathScope* scope);

// ---- <config>/plugins/state.json (G1) ----
struct Grant {
	bool found = false;
	bool enabled = false;
	std::vector<std::string> granted;
	std::string source; // index | file | url | dev
	std::string version;
};
Grant read_grant(std::string_view state_json, std::string_view id);

// ---- the restart policy (G3), of the host and of each native plugin: up to 3 restarts in 5 minutes,
// disabled at the next crash ----
class CrashWindow {
public:
	using Clock = std::chrono::steady_clock;
	explicit CrashWindow(int restarts = 3, std::chrono::seconds window = std::chrono::minutes(5)) : restarts_(restarts), window_(window) {}
	// a crash now: true when the restarts within the window are used up (stop restarting)
	bool crashed(Clock::time_point now = Clock::now());
	int recent(Clock::time_point now = Clock::now());
	void reset() { times_.clear(); }

private:
	int restarts_;
	std::chrono::seconds window_;
	std::deque<Clock::time_point> times_;
};

// a plugin id of the manifest: publisher.name, [a-z0-9-.]
bool valid_plugin_id(std::string_view id);
// a command a plugin may register: its id, a dot, then [A-Za-z0-9_.-]
bool command_owned_by(std::string_view command, std::string_view plugin_id);

} // namespace ed::plugins
