// One Lua plugin inside odin-plugin-host (docs/plans/plugins.md G3): its own lua_State, a sandbox of
// the safe standard libraries only (string, table, math, utf8, coroutine and a filtered base; no io,
// os, package, debug, no bytecode), `require` limited to the plugin's folder, a memory limit (a
// custom allocator) and a budget per slice of Lua (a count hook: time, and instructions when set).
//
// Every entry into the plugin (the main chunk, a command, an event handler, a timer, a bot's tool
// call) runs as a task: a coroutine of its own. An odin.* call that needs the editor sends a request
// and yields the task; the editor's answer resumes it with the result (or raises the error in it),
// so `local text = odin.workspace.read(path)` reads as a plain call. A task that errors, a slice
// that runs past its budget or a heap past its limit fails the plugin: it is unloaded (the host and
// the other plugins go on) and the editor is told (`plugin.failed`).
#pragma once

#include "core/json.hpp"

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

struct lua_State;
struct lua_Debug;

// called by the C loops of the string and table libraries (lua_budget.h)
void odin_lua_tick(size_t work);

namespace ed::plugin_host {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

struct Limits {
	int time_ms = 2000;           // one slice: a handler from its start or its last wait to its end or next wait
	long long instructions = 0;   // per slice as well (0: no limit beyond the time)
	size_t memory = 64u << 20;    // the plugin's whole Lua heap
};

class Host;

class LuaPlugin {
public:
	LuaPlugin(Host& host, std::string id, fs::path dir, std::string main, std::vector<std::string> granted, Json settings, Limits limits);
	~LuaPlugin();
	LuaPlugin(const LuaPlugin&) = delete;
	LuaPlugin& operator=(const LuaPlugin&) = delete;

	// creates the state and runs the main chunk; `reply_id` (the editor's plugin.load) is answered
	// when the chunk ends: { id, commands } or the error (the plugin is then failed)
	void start(const Json& reply_id);
	// command.invoke: the command's function called with `args`, its first result the reply
	void invoke(const Json& reply_id, const std::string& command, const Json& args);
	// ai.tool.call: a bot called a tool the plugin registered
	void call_tool(const Json& reply_id, const std::string& tool, const Json& args);
	// an event notification: every handler of `kind` runs (a task each)
	void event(const std::string& kind, const Json& data);
	// the editor answered call `call_id` of this plugin
	void deliver(long long call_id, bool ok, const Json& value);

	Clock::time_point next_due() const; // time_point::max() when no timer
	void run_due(Clock::time_point now);

	const std::string& id() const { return id_; }
	bool dead() const { return dead_; }
	const std::string& failure() const { return failure_; }
	bool has_command(const std::string& command) const { return commands_.count(command) != 0; }
	std::vector<std::string> commands() const;
	size_t handlers(const std::string& kind) const;
	size_t memory_used() const { return used_; }
	size_t tasks() const { return tasks_.size(); }
	size_t waiting_calls() const { return calls_.size(); }
	const std::vector<std::string>& granted() const { return granted_; }

private:
	struct Task {
		lua_State* co = nullptr;
		int ref = -2;           // LUA_NOREF
		Json reply_id;          // the editor's request this task answers (null: none)
		bool replies = false;
		std::string what;       // "main", "command x", "event file_saved"...
		long long waiting_call = 0;
		long long waiting_timer = 0;
	};
	struct Timer {
		long long id = 0;
		Clock::time_point due;
		int interval_ms = 0; // 0: once
		int fn = -2;         // the callback (LUA_NOREF for a sleep)
		Task* sleeper = nullptr;
	};

	// the C functions of the odin.* table and the sandbox
	friend struct Api;
	friend void ::odin_lua_tick(size_t work);
	static LuaPlugin* of(lua_State* L);
	static void* allocate(void* ud, void* ptr, size_t osize, size_t nsize);
	static void hook(lua_State* L, lua_Debug* ar);

	bool create_state(std::string& error);
	void install_sandbox();
	void install_api();
	Task* new_task(std::string what, const Json* reply_id);
	Task* task_of(lua_State* L);
	// runs a task's slice: `nargs` values on its stack (a function and its arguments the first time)
	void resume(Task* task, int nargs);
	void finish(Task* task, bool ok, Json value, const std::string& error);
	void drop_task(Task* task);
	void fail(const std::string& reason);
	void poison(lua_State* L, std::string reason);
	// raises an error in L when the slice is out of time, instructions or memory
	void check_budget(lua_State* L);
	// a notification of the plugin (a status item, a toast, a log line): false when it sends too many
	bool may_notify();
	void start_function(int fn_ref, std::string what, const Json* reply_id, const Json* arg);
	long long add_timer(int interval_ms, int fn, Task* sleeper, bool repeat);

	Host& host_;
	std::string id_;
	fs::path dir_;
	std::string main_;
	std::vector<std::string> granted_;
	Json settings_;
	Limits limits_;

	lua_State* L_ = nullptr;
	size_t used_ = 0;
	bool enforce_ = false;      // the memory limit applies (while Lua runs; the host's own pushes may exceed it)
	bool memory_hit_ = false;
	std::string poison_;        // the budget or the heap ran out: every instruction from now on errors
	Clock::time_point slice_start_{};
	long long slice_instructions_ = 0;
	unsigned calls_seen_ = 0;   // function calls since the last look at the clock
	size_t ticks_ = 0;          // work in C loops since then (odin_lua_tick)
	Task* current_ = nullptr;
	lua_State* active_ = nullptr;      // the coroutine that runs now: the task's, or one of the plugin's own
	static LuaPlugin* running_;        // the plugin whose slice runs (Lua runs on one thread)
	double notify_tokens_ = 0;         // may_notify: a burst, refilled with time
	Clock::time_point notify_refill_{};
	bool log_dropped_ = false;

	bool dead_ = false;
	std::string failure_;
	std::map<lua_State*, std::unique_ptr<Task>> tasks_;
	std::map<long long, Task*> calls_;
	std::map<std::string, int> commands_;                       // command id -> function ref
	std::map<std::string, int> tools_;                          // ai tool name -> function ref
	std::map<std::string, std::vector<std::pair<long long, int>>> handlers_; // kind -> (handle, function ref)
	long long next_handle_ = 1;
	std::map<long long, Timer> timers_;
	long long next_timer_ = 1;
};

// Lua values <-> JSON (exposed for the tests): an array is a table with keys 1..n only; an empty
// table is sent as {}; functions, threads and userdata cannot be sent
Json lua_to_json(lua_State* L, int index, std::string& error, int depth = 0);
void push_json(lua_State* L, const Json& value, int depth = 0);

} // namespace ed::plugin_host
