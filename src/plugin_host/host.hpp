// odin-plugin-host's dispatcher (docs/plans/plugins.md G3): the editor's requests and notifications
// in (plugin.load / unload, command.invoke, ai.tool.call, event, host.ping, host.shutdown), the
// plugins' requests out (with "plugin": id in their params) and the editor's answers routed back to
// the task that waits for each. Single-threaded: main.cpp feeds it lines from stdin and runs the
// timers; `send` writes one line to stdout. The tests drive it with a fake `send`.
#pragma once

#include "core/json.hpp"
#include "plugin_host/lua_plugin.hpp"

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>

namespace ed::plugin_host {

inline constexpr const char* kHostVersion = "1.0.0";

class Host {
public:
	using Send = std::function<void(const std::string& line)>;
	explicit Host(Send send);
	~Host();
	Host(const Host&) = delete;
	Host& operator=(const Host&) = delete;

	// the editor's limits for every plugin (plugin.load may lower them; ODIN_PLUGIN_TIME_MS /
	// ODIN_PLUGIN_MEMORY_MB set them for the whole host)
	void set_default_limits(Limits limits) { defaults_ = limits; }
	const Limits& default_limits() const { return defaults_; }

	// `host.ready` to the editor (once, at start)
	void announce();
	// one line from the editor; a malformed one is answered with a parse error (when it has an id)
	void handle_line(std::string_view line);
	void handle(const Json& message);

	Clock::time_point next_deadline() const;
	void run_timers(Clock::time_point now);
	// failed plugins closed (after the message that failed them was handled)
	void sweep();
	bool quitting() const { return quit_; }

	// from the plugins
	long long request(const LuaPlugin& from, std::string_view method, Json params);
	void notify(std::string_view method, Json params);
	void reply(const Json& id, Json result);
	void reply_error(const Json& id, int code, std::string_view message);
	void plugin_failed(const LuaPlugin& plugin, const std::string& reason);
	void log(const std::string& plugin, std::string_view level, std::string_view message);

	// Which plugin runs Lua now, for main.cpp's watchdog thread: a slice stuck in one long C call
	// (nothing there looks at the budget) ends the process, with that plugin named.
	void slice_begin(const std::string& plugin);
	void slice_end();
	unsigned long long slice() const { return slice_.load(); } // changes with every slice; 0: none runs
	std::string slice_plugin() const;

	LuaPlugin* find(const std::string& id);
	size_t plugin_count() const { return plugins_.size(); }

private:
	void handle_request(const Json& id, const std::string& method, const Json& params);
	void handle_notification(const std::string& method, const Json& params);
	void handle_response(const Json& message);
	void write(const Json& message);

	Send send_;
	Limits defaults_;
	std::map<std::string, std::unique_ptr<LuaPlugin>> plugins_;
	std::vector<std::unique_ptr<LuaPlugin>> closing_; // failed or replaced: closed by sweep()
	std::map<long long, std::string> calls_;          // a request of ours -> the plugin that made it
	long long next_id_ = 1;
	bool quit_ = false;
	std::atomic<unsigned long long> slice_{ 0 };
	unsigned long long slices_ = 0;
	mutable std::mutex slice_mutex_;
	std::string slice_plugin_;
};

} // namespace ed::plugin_host
