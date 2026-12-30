// Native-executable plugins (docs/plans/plugins.md B2 escape hatch, G1 `native`, G3, P6): a plugin
// may ship its own program per platform instead of (or next to) Lua code:
//
//   native = { "macos-arm64" = "bin/hello", "linux-x86_64" = "bin/hello", "windows-x86_64" = "bin/hello.exe" }
//   permissions = ["native", ...]
//
// The editor starts that program (core/process spawn_tree: the whole tree stops with it) and speaks
// the same line-delimited JSON-RPC 2.0 as odin-plugin-host (G3): the editor sends plugin.load /
// plugin.unload / command.invoke / ai.tool.call and `event` notifications; the program sends
// commands.register, workspace.*, ui.*, log.write... requests. One program serves one plugin.
//
// Native code is trusted code: it needs the `native` permission declared and granted (with an
// explicit approval that says "Runs native code"), and gets the same crash policy as the host: a
// crash restarts it, 3 times in 5 minutes, then the plugin is disabled with a notice; a request it
// does not answer within its budget counts as a hang (the process is killed: a crash).
//
// What a program asks goes through plugins/native_hub to plugins/host_client, as a Lua plugin's requests.
// A request to it that waits for the editor (a dialog it opened) is not a hang. In a remote workspace the
// program runs on the remote through a Spawner of remote/remote_plugins.
#pragma once

#include "core/json.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace ed::plugins {

namespace fs = std::filesystem;

inline constexpr const char* kNativePermission = "native";
// the badge the Plugins modal and the approval show beside a native plugin
inline constexpr const char* kNativeBadge = "Runs native code";

// ---- platforms ----

// this build's platform as the manifest names it: macos-arm64, macos-x86_64, linux-x86_64,
// linux-arm64, windows-x86_64, windows-arm64
std::string native_platform();
// "Darwin"/"darwin"/"macos", "Linux", "Windows"/"windows" x "x86_64"/"amd64"/"arm64"/"aarch64";
// "" when unknown
std::string native_platform(std::string_view os, std::string_view arch);
// the keys tried for a platform, best first: the exact one, then what runs there too
// (macos-arm64: macos-universal, macos-x86_64 through Rosetta; windows-arm64: windows-x86_64)
std::vector<std::string> platform_candidates(const std::string& platform);

using NativeMap = std::vector<std::pair<std::string, std::string>>; // platform -> path in the package

// the manifest's `native` table (a parsed odin-plugin.toml as Json); empty when there is none
NativeMap native_map(const Json& manifest);

struct NativeResolution {
	fs::path exe;         // the program (absolute) when found
	std::string platform; // the key used
	std::string relative; // the path as the manifest gave it
	std::string error;    // why not: no build for this platform, outside the package, missing
	bool ok() const { return error.empty(); }
};
// the program of `platform` in a plugin folder; `check_file`: it must exist (false for a remote
// platform: only the path is resolved)
NativeResolution resolve_native(const NativeMap& map, const std::string& platform, const fs::path& plugin_dir, bool check_file = true);

// may a native plugin start? It declares `native` and the user granted it; `why` says what is missing
bool native_allowed(const std::vector<std::string>& declared, const std::vector<std::string>& granted, std::string& why);
// the approval's text (install and when an update adds `native`)
std::string native_approval_text(const std::string& name, const std::string& publisher, const std::string& platform, const std::string& relative);

// ---- crash policy (G3: 3 restarts in 5 minutes, then disabled) ----

struct RestartPolicy {
	using Clock = std::chrono::steady_clock;
	int max_restarts = 3;
	std::chrono::seconds window{ 300 };
	std::deque<Clock::time_point> crashes;
	// a crash at `now`: true when it may be restarted, false when it has crashed too often
	bool on_crash(Clock::time_point now);
	// the delay before restart n (1-based): 200 ms, 400 ms, 800 ms...
	static std::chrono::milliseconds backoff(int n);
};

// ---- JSON-RPC 2.0, one message per line ----

struct RpcError {
	int code = 0;
	std::string message;
};
struct RpcResult {
	Json result;
	std::optional<RpcError> error;
	bool ok() const { return !error.has_value(); }
	static RpcResult success(Json value) { return { std::move(value), std::nullopt }; }
	static RpcResult failure(int code, std::string message) { return { {}, RpcError{ code, std::move(message) } }; }
};
inline constexpr int kRpcMethodNotFound = -32601;
inline constexpr int kRpcInvalidParams = -32602;
inline constexpr int kRpcInternal = -32603;
inline constexpr int kRpcDenied = -32001;  // a permission the plugin was not granted
inline constexpr int kRpcTimeout = -32002; // no answer within the budget
inline constexpr int kRpcGone = -32003;    // the process ended

class RpcPeer {
public:
	using Clock = std::chrono::steady_clock;
	using Send = std::function<bool(std::string_view line)>; // one line, without its '\n'
	using Reply = std::function<void(RpcResult)>;
	using RequestHandler = std::function<void(const std::string& method, const Json& params, Reply reply)>;
	using NotificationHandler = std::function<void(const std::string& method, const Json& params)>;

	explicit RpcPeer(Send send) : send_(std::move(send)) {}
	void set_request_handler(RequestHandler h) { on_request_ = std::move(h); }
	void set_notification_handler(NotificationHandler h) { on_notification_ = std::move(h); }

	// bytes from the other side (any thread); whole lines are handled, the rest kept
	void feed(std::string_view chunk);
	// `timeout` 0: no limit. The callback runs once, on the thread that answers / expires / fails it.
	long long request(const std::string& method, Json params, Reply done, std::chrono::milliseconds timeout = {});
	void notify(const std::string& method, Json params);
	// every pending request fails with `code` (the process ended)
	void fail_all(int code, const std::string& message);
	// requests past their deadline fail with kRpcTimeout; how many did (none while the other side waits for an
	// answer of ours: its time starts again after it)
	int expire(Clock::time_point now);
	size_t pending() const;
	// lines that were not JSON-RPC (ignored)
	int bad_lines() const { return bad_lines_; }

	static std::string encode_request(long long id, const std::string& method, const Json& params);
	static std::string encode_notification(const std::string& method, const Json& params);
	static std::string encode_response(const Json& id, const RpcResult& result);

private:
	void handle_line(std::string_view line);
	struct Pending {
		Reply done;
		Clock::time_point deadline{};
		std::chrono::milliseconds timeout{};
	};
	Send send_;
	RequestHandler on_request_;
	NotificationHandler on_notification_;
	mutable std::mutex mutex_;
	std::map<long long, Pending> pending_;
	long long next_id_ = 1;
	std::string buffer_;
	int bad_lines_ = 0;
	std::shared_ptr<std::atomic<int>> serving_ = std::make_shared<std::atomic<int>>(0); // its requests not answered yet
};

// ---- the process ----

struct NativeSpec {
	std::string id, name, version;
	std::vector<std::string> argv; // the program (absolute, as the machine that runs it sees it) and its arguments
	std::string cwd;               // where it runs (an editor path; a remote spawner maps it)
	std::string dir;               // the plugin's folder as the program sees it (plugin.load's `dir`)
	std::vector<std::string> granted;
	Json settings = Json::object();
	std::vector<std::string> env; // NAME=value
};

// a running program's pipes (local: core/process; remote: a Host's ProcessHandle)
class PluginTransport {
public:
	virtual ~PluginTransport() = default;
	virtual bool write(std::string_view data) = 0;
	virtual void kill() = 0;
	virtual long long pid() const { return 0; }
};
struct TransportCallbacks {
	std::function<void(std::string_view)> on_stdout, on_stderr;
	std::function<void(int code)> on_exit; // once
};
// starts the program; null with `error` when it cannot
using Spawner = std::function<std::unique_ptr<PluginTransport>(const NativeSpec& spec, TransportCallbacks callbacks, std::string& error)>;
// this machine (Process::spawn_tree, stderr apart)
Spawner local_spawner();

enum class NativeState { Stopped, Starting, Running, Restarting, Disabled };
const char* to_string(NativeState state);

struct NativeOptions {
	std::chrono::milliseconds load_timeout{ 10000 };    // plugin.load
	std::chrono::milliseconds request_timeout{ 30000 }; // command.invoke, ai.tool.call: a hang past it
	bool restart = true;
	RestartPolicy policy;
};

class NativePlugin : public std::enable_shared_from_this<NativePlugin> {
public:
	struct Callbacks {
		// a request of the program (commands.register, workspace.read...): answer on any thread
		RpcPeer::RequestHandler on_request;
		RpcPeer::NotificationHandler on_notification;
		// state changes, with a notice when it crashed / was disabled (any thread)
		std::function<void(NativeState state, const std::string& message)> on_state;
		std::function<void(std::string_view text)> on_stderr; // its log (the Plugin Log)
	};
	using Options = NativeOptions;

	static std::shared_ptr<NativePlugin> create(NativeSpec spec, Callbacks callbacks, Spawner spawner = local_spawner(), Options options = {});
	~NativePlugin();
	NativePlugin(const NativePlugin&) = delete;
	NativePlugin& operator=(const NativePlugin&) = delete;

	// spawns it and sends plugin.load; false with `error` when it could not start
	bool start(std::string& error);
	// plugin.unload, then the process ends (no restart)
	void stop();
	// command.invoke { id, command, args } -> its result
	void invoke_command(const std::string& command, Json args, RpcPeer::Reply done);
	// ai.tool.call { id, tool, args } (P4)
	void call_tool(const std::string& tool, Json args, RpcPeer::Reply done);
	// `event` notification { id, kind, data }
	void send_event(const std::string& kind, Json data);
	// any request to the program
	void request(const std::string& method, Json params, RpcPeer::Reply done, std::chrono::milliseconds timeout = {});

	NativeState state() const;
	const NativeSpec& spec() const { return spec_; }
	int restarts() const;
	long long pid() const;
	// the user enabled it again after it was disabled: the crash history is forgotten
	void reset_policy();

private:
	NativePlugin(NativeSpec spec, Callbacks callbacks, Spawner spawner, Options options);
	bool spawn_locked(std::string& error, std::unique_lock<std::mutex>& lock);
	void on_exit(int generation, int code);
	void set_state(NativeState state, const std::string& message);
	void watchdog();

	NativeSpec spec_;
	Callbacks callbacks_;
	Spawner spawner_;
	Options options_;
	mutable std::mutex mutex_;
	std::unique_ptr<PluginTransport> transport_;
	std::shared_ptr<RpcPeer> peer_;
	NativeState state_ = NativeState::Stopped;
	int generation_ = 0, restarts_ = 0;
	bool stopping_ = false, closed_ = false;
	std::thread watchdog_;
	std::vector<std::thread> restarters_;
	std::condition_variable wake_;
};

} // namespace ed::plugins
