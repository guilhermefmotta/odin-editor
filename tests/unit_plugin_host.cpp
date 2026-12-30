// The plugin host (docs/plans/plugins.md G3): the protocol (plugin.load / command.invoke / event /
// the plugins' requests answered), the sandbox (no io / os / package / debug, no bytecode, require
// only inside the plugin's folder), the budgets (time, instructions, memory, a pcall around a loop
// does not escape them) and a failing plugin unloaded while the others go on, the permission checks
// (the host's and the editor's: paths, URLs, grants of state.json), the restart policy and the
// manifest stub. Drives plugin_host::Host directly with a fake stdout.
#include "plugin_host/host.hpp"
#include "plugins/host_protocol.hpp"

#include "lauxlib.h"
#include "lua.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(condition)                                                    \
	do {                                                                    \
		++g_checks;                                                         \
		if (!(condition)) {                                                 \
			++g_failures;                                                   \
			std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #condition); \
		}                                                                   \
	} while (0)

namespace fs = std::filesystem;
using ed::Json;
using namespace ed::plugins;
using ed::plugin_host::Host;
using ed::plugin_host::Limits;

fs::path g_root;

fs::path write_plugin(const std::string& name, const std::string& main, const std::vector<std::pair<std::string, std::string>>& more = {}) {
	const fs::path dir = g_root / name;
	fs::create_directories(dir);
	std::ofstream(dir / "main.lua", std::ios::binary) << main;
	for (const auto& [file, text] : more) {
		fs::create_directories((dir / file).parent_path());
		std::ofstream(dir / file, std::ios::binary) << text;
	}
	return dir;
}

struct Fake {
	std::vector<Json> out;
	Host host{ [this](const std::string& line) {
		auto j = Json::parse(line);
		out.push_back(j ? *j : Json("unparsed: " + line));
	} };
	long long next = 1000;

	Fake(int time_ms = 300) {
		Limits l;
		l.time_ms = time_ms;
		l.memory = 64u << 20;
		host.set_default_limits(l);
	}
	void send(const Json& m) {
		host.handle(m);
		host.sweep();
	}
	long long request(const std::string& method, Json params) {
		const long long id = next++;
		send(rpc_request(id, method, std::move(params)));
		return id;
	}
	long long load(const std::string& id, const fs::path& dir, std::vector<std::string> granted = {}, Json limits = Json()) {
		Json g = Json::array();
		for (auto& p : granted) g.push(p);
		Json params = Json::object({ { "id", id }, { "dir", dir.generic_string() }, { "main", "main.lua" }, { "granted", std::move(g) },
			{ "settings", Json::object({ { "greeting", "hey" } }) } });
		if (!limits.is_null()) params.set("limits", limits);
		return request("plugin.load", std::move(params));
	}
	// the answer to request `id` (null when there is none yet)
	const Json* answer(long long id) const {
		for (const Json& m : out)
			if (m["method"].as_string().empty() && m["id"].is_number() && static_cast<long long>(m["id"].as_number()) == id) return &m;
		return nullptr;
	}
	const Json* last(const std::string& method) const {
		for (auto it = out.rbegin(); it != out.rend(); ++it)
			if ((*it)["method"].as_string() == method) return &*it;
		return nullptr;
	}
	size_t count(const std::string& method) const {
		size_t n = 0;
		for (const Json& m : out) n += m["method"].as_string() == method;
		return n;
	}
	bool logged(const std::string& needle) const {
		for (const Json& m : out)
			if (m["method"].as_string() == "log.write" && m["params"]["message"].as_string().find(needle) != std::string::npos) return true;
		return false;
	}
	void respond(const Json& request, Json result) { send(rpc_result(request["id"], std::move(result))); }
	void respond_error(const Json& request, const std::string& why) { send(rpc_error(request["id"], kErrDenied, why)); }
};

void test_protocol() {
	Fake f;
	f.host.announce();
	CHECK(f.out.size() == 1 && f.out[0]["method"].as_string() == "host.ready" && f.out[0]["params"]["api"].as_int() == 1);

	const fs::path dir = write_plugin("hello", R"(
		odin.log.info("hello", odin.plugin.id, odin.plugin.settings.greeting)
		odin.commands.register("acme.hello.greet", function(args)
			local text = odin.workspace.read(args.file or "README.md")
			return { said = "hi " .. (args.name or "?"), length = #text, nested = { 1, 2, 3 } }
		end, { title = "Acme: Greet" })
		odin.commands.register("acme.hello.plain", function() return 42 end)
		odin.commands.register("acme.hello.active", function() return odin.editor.active({ text = true }) end)
		odin.events.on("file_saved", function(d) odin.log.info("saved " .. d.path) end)
		odin.ui.status.set({ id = "s", text = "ready" })
	)");
	const long long load = f.load("acme.hello", dir, { "fs:workspace" });
	const Json* a = f.answer(load);
	CHECK(a && a->has("result"));
	CHECK(a && (*a)["result"]["commands"].size() == 3 && (*a)["result"]["events"][0].as_string() == "file_saved");
	CHECK(f.logged("hello acme.hello hey"));
	const Json* reg = nullptr;
	for (const Json& m : f.out)
		if (m["method"].as_string() == "commands.register" && m["params"]["command"].as_string() == "acme.hello.greet") reg = &m;
	CHECK(reg && !reg->has("id") && (*reg)["params"]["plugin"].as_string() == "acme.hello" && (*reg)["params"]["title"].as_string() == "Acme: Greet");
	const Json* status = f.last("ui.status.set");
	CHECK(status && !status->has("id") && (*status)["params"]["text"].as_string() == "ready" && (*status)["params"]["plugin"].as_string() == "acme.hello");

	// a command that waits for the editor: the request goes out, the answer resumes it
	const long long inv = f.request("command.invoke", Json::object({ { "id", "acme.hello" }, { "command", "acme.hello.greet" },
		{ "args", Json::object({ { "name", "bob" }, { "file", "a.txt" } }) } }));
	CHECK(!f.answer(inv));
	const Json* read = f.last("workspace.read");
	CHECK(read && read->has("id") && (*read)["params"]["path"].as_string() == "a.txt" && (*read)["params"]["plugin"].as_string() == "acme.hello");
	if (read) f.respond(*read, Json("12345"));
	a = f.answer(inv);
	CHECK(a && (*a)["result"]["said"].as_string() == "hi bob" && (*a)["result"]["length"].as_int() == 5);
	CHECK(a && (*a)["result"]["nested"].is_array() && (*a)["result"]["nested"].size() == 3);
	const long long plain = f.request("command.invoke", Json::object({ { "id", "acme.hello" }, { "command", "acme.hello.plain" } }));
	CHECK(f.answer(plain) && (*f.answer(plain))["result"].as_int() == 42);

	f.request("command.invoke", Json::object({ { "id", "acme.hello" }, { "command", "acme.hello.active" } }));
	CHECK(f.last("editor.active") && (*f.last("editor.active"))["params"]["text"].as_bool());

	// the editor refuses a call: the error is raised in the plugin (uncaught: the plugin stops)
	const long long inv2 = f.request("command.invoke", Json::object({ { "id", "acme.hello" }, { "command", "acme.hello.greet" }, { "args", Json::object() } }));
	read = f.last("workspace.read");
	if (read) f.respond_error(*read, "permission denied: outside the workspace");
	a = f.answer(inv2);
	CHECK(a && a->has("error") && (*a)["error"]["message"].as_string().find("outside the workspace") != std::string::npos);
	CHECK(f.count("plugin.failed") == 1);
	CHECK(f.host.find("acme.hello") == nullptr);

	// load again (hot reload), events, unknown command, unknown method, a malformed line
	f.load("acme.hello", dir, { "fs:workspace" });
	CHECK(f.host.find("acme.hello") != nullptr);
	f.send(rpc_notification("event", Json::object({ { "kind", "file_saved" }, { "data", Json::object({ { "path", "/w/x.c" } }) } })));
	CHECK(f.logged("saved /w/x.c"));
	const long long nope = f.request("command.invoke", Json::object({ { "id", "acme.hello" }, { "command", "acme.hello.nope" } }));
	CHECK(f.answer(nope) && f.answer(nope)->has("error"));
	const long long unknown = f.request("what.ever", Json::object());
	CHECK(f.answer(unknown) && (*f.answer(unknown))["error"]["code"].as_int() == kErrUnknownMethod);
	const size_t before = f.out.size();
	f.host.handle_line("{not json");
	CHECK(f.out.size() == before + 1 && f.out.back()["error"]["code"].as_int() == -32700);
	const long long ping = f.request("host.ping", Json::object());
	CHECK(f.answer(ping) && (*f.answer(ping))["result"]["plugins"][0].as_string() == "acme.hello");
	const long long bad = f.request("plugin.load", Json::object({ { "id", "Not An Id" }, { "dir", "/x" } }));
	CHECK(f.answer(bad) && f.answer(bad)->has("error"));
	const long long unload = f.request("plugin.unload", Json::object({ { "id", "acme.hello" } }));
	CHECK(f.answer(unload) && (*f.answer(unload))["result"]["unloaded"].as_bool());
	CHECK(f.host.plugin_count() == 0);
	f.request("host.shutdown", Json::object());
	CHECK(f.host.quitting());
}

void test_sandbox() {
	Fake f;
	const fs::path dir = write_plugin("sandbox", R"(
		local r = {}
		r.io, r.os, r.package, r.debug = io == nil, os == nil, package == nil, debug == nil
		r.dofile, r.loadfile, r.dump = dofile == nil, loadfile == nil, string.dump == nil
		r.strmeta_dump = getmetatable("").__index.dump == nil
		local f, err = load("\27Lua\84\0", "x")
		r.bytecode = f == nil
		r.text_load = load("return 1 + 1")() == 2
		local env_f = load("return value", "x", "t", { value = 7 })
		r.env = env_f() == 7
		r.require_up = not pcall(require, "../outside")
		r.require_abs = not pcall(require, "/etc/passwd")
		r.require_os = not pcall(require, "os")
		r.require_dots = not pcall(require, "lib..x")
		local ok, lib = pcall(require, "lib.util")
		r.require_own = ok and lib.twice(4) == 8 and require("lib.util") == lib
		r.gc_stop = not pcall(collectgarbage, "stop")
		r.gc_count = type(collectgarbage("count")) == "number"
		r.coroutines = coroutine.wrap(function() coroutine.yield(5) end)() == 5
		r.utf8 = utf8.len("ação") == 4
		r.math = math.floor(2.5) == 2
		odin.commands.register("t.sandbox.result", function() return r end)
		-- an odin.* call that waits, from a coroutine of the plugin's own: refused, not hung
		odin.commands.register("t.sandbox.inner", function()
			local co = coroutine.create(function() return odin.workspace.read("x") end)
			local ok2, e = coroutine.resume(co)
			return { ok = ok2, err = tostring(e) }
		end)
		odin.commands.register("t.sandbox.time", function() return { now = odin.time(), year = odin.date("%Y"), bad = pcall(odin.date, "%n") } end)
	)", { { "lib/util.lua", "local M = {} function M.twice(x) return x * 2 end return M" } });
	fs::create_directories(g_root);
	std::ofstream(g_root / "outside.lua") << "return 1";
	const long long load = f.load("t.sandbox", dir, { "fs:workspace" });
	CHECK(f.answer(load) && f.answer(load)->has("result"));
	const long long id = f.request("command.invoke", Json::object({ { "id", "t.sandbox" }, { "command", "t.sandbox.result" } }));
	const Json* a = f.answer(id);
	CHECK(a != nullptr);
	if (a) {
		const Json& r = (*a)["result"];
		for (const char* key : { "io", "os", "package", "debug", "dofile", "loadfile", "dump", "strmeta_dump", "bytecode", "text_load", "env", "require_up",
				 "require_abs", "require_os", "require_dots", "require_own", "gc_stop", "gc_count", "coroutines", "utf8", "math" }) {
			if (!r[key].as_bool()) std::printf("sandbox check %s failed\n", key);
			CHECK(r[key].as_bool());
		}
	}
	const long long inner = f.request("command.invoke", Json::object({ { "id", "t.sandbox" }, { "command", "t.sandbox.inner" } }));
	a = f.answer(inner);
	CHECK(a && !(*a)["result"]["ok"].as_bool() && (*a)["result"]["err"].as_string().find("from a handler") != std::string::npos);
	CHECK(!f.last("workspace.read")); // never sent
	const long long t = f.request("command.invoke", Json::object({ { "id", "t.sandbox" }, { "command", "t.sandbox.time" } }));
	a = f.answer(t);
	CHECK(a && (*a)["result"]["now"].as_number() > 1.7e9 && (*a)["result"]["year"].as_string().size() == 4 && !(*a)["result"]["bad"].as_bool());

	// a command id outside the plugin's own: refused when it registers
	const fs::path bad = write_plugin("badcmd", R"(odin.commands.register("file.save", function() end))");
	const long long lb = f.load("t.badcmd", bad);
	CHECK(f.answer(lb) && f.answer(lb)->has("error") && (*f.answer(lb))["error"]["message"].as_string().find("must start with") != std::string::npos);
	// a main outside its folder
	const long long escape = f.request("plugin.load", Json::object({ { "id", "t.escape" }, { "dir", dir.generic_string() }, { "main", "../outside.lua" } }));
	CHECK(f.answer(escape) && f.answer(escape)->has("error"));
}

void test_budgets() {
	// the cases about time on a short budget; the others with time to spare, whatever else the machine does
	Fake quick(200), roomy(30000);
	const fs::path good = write_plugin("good", R"(odin.commands.register("t.good.ping", function() return "pong" end))");
	quick.load("t.good", good);
	roomy.load("t.good", good);

	struct Case {
		const char* name;
		const char* code;
		const char* reason;
		Json limits;
	};
	const Case cases[] = {
		{ "loop", "odin.commands.register('t.loop.go', function() while true do end end)", "time budget", Json() },
		{ "pcallloop", "odin.commands.register('t.pcallloop.go', function() while true do pcall(function() while true do end end) end end)", "time budget", Json() },
		{ "coloop", "odin.commands.register('t.coloop.go', function() while true do coroutine.resume(coroutine.create(function() while true do end end)) end end)",
			"time budget", Json() },
		{ "instr", "odin.commands.register('t.instr.go', function() local n = 0 while true do n = n + 1 end end)", "instruction budget",
			Json::object({ { "instructions", 100000 } }) },
		{ "memory", "odin.commands.register('t.memory.go', function() local t = {} for i = 1, 1e9 do t[i] = string.rep('x', 4096) .. i end end)",
			"memory limit", Json::object({ { "memory_mb", 4 } }) },
		{ "pcallmem", "odin.commands.register('t.pcallmem.go', function() local t = {} while true do pcall(function() t[#t + 1] = string.rep('y', 65536) end) end end)",
			"memory limit", Json::object({ { "memory_mb", 4 } }) },
		{ "error", "odin.commands.register('t.error.go', function() local x = nil; return x.field end)", "attempt to index", Json() },
		// ways around the count hook: message handlers and __close run while an error is raised, C loops
		// run no instructions (lua_budget.h)
		{ "msgh", "odin.commands.register('t.msgh.go', function() local function spin() while true do end end xpcall(spin, spin) end)", "time budget", Json() },
		{ "wrapclose", "odin.commands.register('t.wrapclose.go', function() local function spin() while true do end end coroutine.wrap(function() "
			"local x <close> = setmetatable({}, { __close = spin }) spin() end)() end)", "time budget", Json() },
		{ "coclose", "odin.commands.register('t.coclose.go', function() local function spin() while true do end end local co = coroutine.create(function() "
			"local x <close> = setmetatable({}, { __close = spin }) coroutine.yield() end) coroutine.resume(co) coroutine.close(co) end)", "time budget", Json() },
		{ "pattern", "odin.commands.register('t.pattern.go', function() return ('a'):rep(40):find(('a-'):rep(40) .. 'b') end)", "time budget", Json() },
		{ "copattern", "odin.commands.register('t.copattern.go', function() while true do pcall(coroutine.wrap(function() return ('a'):rep(40):find(('a-'):rep(40) .. 'b') end)) end end)",
			"time budget", Json() },
		{ "plainfind", "odin.commands.register('t.plainfind.go', function() return ('a'):rep(2e7):find(('a'):rep(5e6) .. 'b', 1, true) end)", "time budget", Json() },
		{ "emptyrep", "odin.commands.register('t.emptyrep.go', function() return (''):rep(1 << 60) end)", "time budget", Json() },
		{ "move", "odin.commands.register('t.move.go', function() table.move({}, 1, 1 << 52, 2) end)", "time budget", Json() },
		{ "insert", "odin.commands.register('t.insert.go', function() table.insert(setmetatable({}, { __len = function() return 1 << 52 end }), 1, 1) end)", "time budget", Json() },
		{ "longcalls", "odin.commands.register('t.longcalls.go', function() local s = ('x'):rep(2e7) while true do utf8.len(s) end end)", "time budget", Json() },
		{ "gc", "odin.commands.register('t.gc.go', function() setmetatable({}, { __gc = function() while true do end end }) collectgarbage() end)", "__gc is not available", Json() },
		{ "shared", "odin.commands.register('t.shared.go', function() local t = { 1 } for i = 1, 60 do t = { t, t } end odin.ui.toast(t) end)", "too much to send", Json() },
		{ "kinds", "odin.commands.register('t.kinds.go', function() for i = 1, 1e9 do odin.events.on(('x'):rep(1e6) .. i, print) end end)", "a kind too long", Json() },
		{ "timers", "odin.commands.register('t.timers.go', function() for i = 1, 1e9 do odin.timer.after(1e6, print) end end)", "too many timers", Json() },
		{ "toasts", "odin.commands.register('t.toasts.go', function() while true do odin.ui.toast('x') end end)", "too many calls", Json() },
		{ "stack", "local function f(n) return f(n + 1) + 1 end odin.commands.register('t.stack.go', function() return f(1) end)", "stack overflow", Json() },
	};
	for (const Case& c : cases) {
		Fake& f = std::string_view(c.reason) == "time budget" ? quick : roomy;
		const std::string id = std::string("t.") + c.name;
		const fs::path dir = write_plugin(c.name, c.code);
		f.load(id, dir, {}, c.limits);
		CHECK(f.host.find(id) != nullptr);
		const auto started = std::chrono::steady_clock::now();
		const long long inv = f.request("command.invoke", Json::object({ { "id", id }, { "command", id + ".go" } }));
		const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
		const Json* a = f.answer(inv);
		const bool stopped = a && a->has("error") && (*a)["error"]["message"].as_string().find(c.reason) != std::string::npos;
		if (!stopped) std::printf("budget case %s: %s\n", c.name, a ? a->dump().c_str() : "no answer");
		CHECK(stopped);
		if (&f == &quick) CHECK(took < 6000);
		const Json* failed = f.last("plugin.failed");
		CHECK(failed && (*failed)["params"]["plugin"].as_string() == id && (*failed)["params"]["reason"].as_string().find(c.reason) != std::string::npos);
		CHECK(f.host.find(id) == nullptr); // unloaded
		// the other plugin goes on
		const long long ping = f.request("command.invoke", Json::object({ { "id", "t.good" }, { "command", "t.good.ping" } }));
		CHECK(f.answer(ping) && (*f.answer(ping))["result"].as_string() == "pong");
	}
	Fake& f = quick;
	// an endless main chunk: plugin.load answered with the error
	const fs::path dir = write_plugin("mainloop", "while true do end");
	const long long l = f.load("t.mainloop", dir);
	CHECK(f.answer(l) && f.answer(l)->has("error") && (*f.answer(l))["error"]["message"].as_string().find("time budget") != std::string::npos);
	// a slice that waits is a new slice: sleeping 10 times 50 ms with a 200 ms budget is fine
	const fs::path sleeper = write_plugin("sleeper", R"(
		odin.commands.register("t.sleeper.go", function() for i = 1, 6 do odin.sleep(60) end return "rested" end)
		local ticks = 0
		odin.timer.every(50, function() ticks = ticks + 1 end)
		odin.commands.register("t.sleeper.ticks", function() return ticks end)
	)");
	f.load("t.sleeper", sleeper);
	const long long s = f.request("command.invoke", Json::object({ { "id", "t.sleeper" }, { "command", "t.sleeper.go" } }));
	for (int i = 0; i < 100 && !f.answer(s); ++i) {
		std::this_thread::sleep_for(std::chrono::milliseconds(20));
		f.host.run_timers(std::chrono::steady_clock::now());
		f.host.sweep();
	}
	CHECK(f.answer(s) && (*f.answer(s))["result"].as_string() == "rested");
	const long long t = f.request("command.invoke", Json::object({ { "id", "t.sleeper" }, { "command", "t.sleeper.ticks" } }));
	CHECK(f.answer(t) && (*f.answer(t))["result"].as_int() >= 3);
}

// real bytecode (what luac makes), by every way a plugin could load it
void test_bytecode() {
	lua_State* L = luaL_newstate();
	CHECK(luaL_loadstring(L, "return 'ran'") == LUA_OK);
	std::string code;
	lua_dump(L, [](lua_State*, const void* p, size_t n, void* out) {
		static_cast<std::string*>(out)->append(static_cast<const char*>(p), n);
		return 0;
	}, &code, 0);
	CHECK(luaL_loadbufferx(L, code.data(), code.size(), "x", "b") == LUA_OK); // it is valid
	lua_close(L);
	std::string literal = "\"";
	for (const char c : code) {
		char escaped[8];
		std::snprintf(escaped, sizeof(escaped), "\\%03d", static_cast<unsigned char>(c));
		literal += escaped;
	}
	literal += "\"";
	Fake f;
	const fs::path dir = write_plugin("bytecode", "local code = " + literal + R"(
		odin.commands.register("t.bytecode.go", function()
			local r = {}
			r.plain = load(code) == nil
			r.mode_b = load(code, "x", "b") == nil
			r.mode_bt = load(code, "x", "bt", {}) == nil
			r.reader = load(function() return code end) == nil
			r.module = not pcall(require, "compiled")
			return r
		end)
	)", { { "compiled.lua", code } });
	f.load("t.bytecode", dir);
	const long long id = f.request("command.invoke", Json::object({ { "id", "t.bytecode" }, { "command", "t.bytecode.go" } }));
	const Json* a = f.answer(id);
	for (const char* key : { "plain", "mode_b", "mode_bt", "reader", "module" }) CHECK(a && (*a)["result"][key].as_bool());
	const fs::path main = write_plugin("bytemain", code);
	const long long l = f.load("t.bytemain", main);
	CHECK(f.answer(l) && f.answer(l)->has("error") && (*f.answer(l))["error"]["message"].as_string().find("binary chunk") != std::string::npos);
}

// nothing of the globals leads out: every table and metatable a plugin can reach holds known names only
void test_surface() {
	Fake f;
	const fs::path dir = write_plugin("surface", R"(
		odin.commands.register("t.surface.go", function()
			local seen, names = {}, {}
			local function walk(t, path)
				if seen[t] then return end
				seen[t] = true
				for k, v in pairs(t) do
					names[#names + 1] = path .. tostring(k)
					if type(v) == "table" then walk(v, path .. tostring(k) .. ".") end
				end
				local mt = getmetatable(t)
				if type(mt) == "table" then walk(mt, path .. "<meta>.") end
			end
			walk(_G, "")
			walk(getmetatable(""), "<string>.")
			return names
		end)
	)");
	f.load("t.surface", dir);
	const long long id = f.request("command.invoke", Json::object({ { "id", "t.surface" }, { "command", "t.surface.go" } }));
	const Json* a = f.answer(id);
	CHECK(a && (*a)["result"].size() > 100);
	if (!a) return;
	for (const Json& n : (*a)["result"].items()) {
		const std::string name = n.as_string();
		if (name.starts_with("odin.") || name.starts_with("string.") || name.starts_with("table.") || name.starts_with("math.") || name.starts_with("utf8.")
			|| name.starts_with("coroutine.")) {
			CHECK(name != "string.dump");
			continue;
		}
		static const std::vector<std::string> known = { "_G", "_VERSION", "assert", "collectgarbage", "coroutine", "error", "getmetatable", "ipairs", "load", "math",
			"next", "odin", "pairs", "pcall", "print", "rawequal", "rawget", "rawlen", "rawset", "require", "select", "setmetatable", "string", "table", "tonumber",
			"tostring", "type", "utf8", "warn", "xpcall" };
		const bool ok = std::find(known.begin(), known.end(), name) != known.end() || name.starts_with("<string>.");
		if (!ok) std::printf("a global plugins should not see: %s\n", name.c_str());
		CHECK(ok);
	}
}

// files outside the plugin's folder: links and a module that is not a file
void test_files() {
	Fake f;
	const fs::path outside = g_root / "secret.lua";
	std::ofstream(outside) << "return 'secret'";
	const fs::path dir = write_plugin("links", R"(
		odin.commands.register("t.links.go", function()
			local r = {}
			for _, m in ipairs({ "link", "linkdir.secret", "folder", "..secret", "../secret", "\0", "x\0y", "" }) do r[#r + 1] = pcall(require, m) end
			return r
		end)
	)");
	std::error_code ec, ec2;
	fs::create_symlink(outside, dir / "link.lua", ec);
	fs::create_directory_symlink(g_root, dir / "linkdir", ec2);
	fs::create_directories(dir / "folder.lua");
	f.load("t.links", dir);
	const long long id = f.request("command.invoke", Json::object({ { "id", "t.links" }, { "command", "t.links.go" } }));
	const Json* a = f.answer(id);
	CHECK(a && (*a)["result"].size() == 8);
	if (a)
		for (const Json& ran : (*a)["result"].items()) CHECK(!ran.as_bool());
	if (!ec) { // main.lua itself a link out
		const fs::path linked = g_root / "linkedmain";
		fs::create_directories(linked);
		fs::create_symlink(outside, linked / "main.lua", ec);
		const long long l = f.load("t.linkedmain", linked);
		CHECK(f.answer(l) && f.answer(l)->has("error"));
	}
}

// a handler's own coroutine is the host's: resuming it would forge the editor's answer
void test_tasks() {
	Fake f;
	const fs::path dir = write_plugin("forge", R"(
		local co
		odin.commands.register("t.forge.wait", function() co = coroutine.running() return odin.workspace.folders() end)
		odin.commands.register("t.forge.resume", function() return (pcall(coroutine.resume, co, true, "forged")) end)
		odin.commands.register("t.forge.close", function() return (pcall(coroutine.close, co)) end)
		odin.commands.register("t.forge.own", function()
			local c = coroutine.create(function(a) local b = coroutine.yield(a + 1) error("e" .. b) end)
			local ok, v = coroutine.resume(c, 1)
			local ok2, e = coroutine.resume(c, 5)
			local closed, why = coroutine.close(c)
			return { ok = ok, v = v, ok2 = ok2, e = e, closed = closed, status = coroutine.status(c) }
		end)
		local second
		odin.events.on("k", function() odin.events.off(second) end)
		second = odin.events.on("k", function() odin.log.info("second ran") end)
	)");
	f.load("t.forge", dir);
	auto run = [&](const std::string& c) { return f.request("command.invoke", Json::object({ { "id", "t.forge" }, { "command", "t.forge." + c } })); };
	const long long wait = run("wait");
	const long long resume = run("resume"), close = run("close"), own = run("own");
	CHECK(f.answer(resume) && f.answer(resume)->has("result") && !(*f.answer(resume))["result"].as_bool());
	CHECK(f.answer(close) && f.answer(close)->has("result") && !(*f.answer(close))["result"].as_bool());
	CHECK(!f.answer(wait));
	f.respond(*f.last("workspace.folders"), Json::array({ Json("/w") }));
	CHECK(f.answer(wait) && (*f.answer(wait))["result"][0].as_string() == "/w");
	const Json* a = f.answer(own);
	CHECK(a && (*a)["result"]["ok"].as_bool() && (*a)["result"]["v"].as_int() == 2 && !(*a)["result"]["ok2"].as_bool());
	CHECK(a && (*a)["result"]["e"].as_string().find("e5") != std::string::npos && !(*a)["result"]["closed"].as_bool() && (*a)["result"]["status"].as_string() == "dead");
	// a handler removed by the one before it does not run, and the plugin goes on
	f.send(rpc_notification("event", Json::object({ { "kind", "k" }, { "data", Json::object() } })));
	CHECK(!f.logged("second ran") && f.host.find("t.forge") != nullptr);
}

void test_host_permissions() {
	Fake f;
	const fs::path dir = write_plugin("noperm", R"(
		odin.commands.register("t.noperm.read", function()
			local ok, err = pcall(odin.workspace.read, "a.txt")
			local ok2, err2 = pcall(odin.http.request, { url = "https://evil.example.com/" })
			local ok3, err3 = pcall(odin.process.spawn, { command = { "rm", "-rf", "/" } })
			local ok4 = pcall(odin.secrets.get, "token")
			local ok5, err5 = pcall(odin.commands.execute, "file.save")
			local ok6 = pcall(odin.ai.tools.register, { name = "x", description = "x", handler = function() end })
			return { command = ok5, command_err = tostring(err5), tool = ok6, read = ok, read_err = tostring(err), http = ok2, http_err = tostring(err2), spawn = ok3, secrets = ok4 }
		end)
		odin.commands.register("t.noperm.http", function() return odin.http.request({ url = "https://api.github.com/x" }) end)
	)");
	f.load("t.noperm", dir, { "network:api.github.com" });
	const long long id = f.request("command.invoke", Json::object({ { "id", "t.noperm" }, { "command", "t.noperm.read" } }));
	const Json* a = f.answer(id);
	CHECK(a && !(*a)["result"]["read"].as_bool() && (*a)["result"]["read_err"].as_string().find("fs:workspace") != std::string::npos);
	CHECK(a && !(*a)["result"]["http"].as_bool() && (*a)["result"]["http_err"].as_string().find("network:evil.example.com") != std::string::npos);
	CHECK(a && !(*a)["result"]["spawn"].as_bool() && !(*a)["result"]["secrets"].as_bool());
	CHECK(a && !(*a)["result"]["command"].as_bool() && (*a)["result"]["command_err"].as_string().find("commands") != std::string::npos);
	CHECK(a && !(*a)["result"]["tool"].as_bool() && !f.last("commands.execute") && !f.last("ai.tools.register"));
	// nothing of that left the host
	CHECK(!f.last("workspace.read") && !f.last("http.request") && !f.last("process.spawn") && !f.last("secrets.get"));
	f.request("command.invoke", Json::object({ { "id", "t.noperm" }, { "command", "t.noperm.http" } }));
	const Json* http = f.last("http.request");
	CHECK(http && (*http)["params"]["url"].as_string() == "https://api.github.com/x");
}

void test_editor_checks() {
	const fs::path ws = g_root / "ws";
	fs::create_directories(ws / "src");
	const fs::path plugin = g_root / "pl";
	fs::create_directories(plugin);
	PathScope scope;
	scope.roots = { ws };
	scope.plugin_dir = plugin;
	const std::vector<std::string> none, wsonly = { "fs:workspace" }, any = { "fs:any" };
	CHECK(check_path("src/a.c", scope, wsonly, false).empty());
	CHECK(check_path((ws / "src/a.c").generic_string(), scope, wsonly, true).empty());
	CHECK(!check_path("src/a.c", scope, none, false).empty());
	CHECK(!check_path("../outside.txt", scope, wsonly, false).empty());
	CHECK(!check_path("src/../../outside.txt", scope, wsonly, false).empty());
	CHECK(!check_path((g_root / "elsewhere.txt").generic_string(), scope, wsonly, false).empty());
	CHECK(check_path((g_root / "elsewhere.txt").generic_string(), scope, any, true).empty());
	CHECK(check_path((plugin / "data.json").generic_string(), scope, none, false).empty()); // its own files
	CHECK(!check_path((plugin / "data.json").generic_string(), scope, none, true).empty());   // not written
	CHECK(!check_path((ws.generic_string() + "-sibling/x"), scope, wsonly, false).empty());   // a prefix is not a folder
#ifndef _WIN32
	// a symbolic link out of the workspace is outside
	std::error_code ec;
	fs::create_directory_symlink(g_root, ws / "link", ec);
	if (!ec) CHECK(!check_path("link/elsewhere.txt", scope, wsonly, false).empty());
#endif
	CHECK(url_host("https://user@API.github.com:443/x?y") == "api.github.com");
	CHECK(url_host("ftp://x") == "");
	CHECK(url_host("https://{evil.com,x}.github.com/") == "" && url_host("https://a b/") == "" && url_host("https://api.github.com\\@evil.com/") == "evil.com");
	CHECK(check_url("https://api.github.com/repos", { "network:api.github.com" }).empty());
	CHECK(!check_url("https://api.github.com.evil.com/", { "network:api.github.com" }).empty());
	CHECK(check_url("https://uploads.github.com/", { "network:*.github.com" }).empty());
	CHECK(!check_url("https://github.com.evil/", { "network:*.github.com" }).empty());
	CHECK(check_url("http://anything/", { "network:*" }).empty());
	CHECK(check_request("ui.toast", Json::object(), none, &scope).empty());
	CHECK(!check_request("workspace.read", Json::object({ { "path", "src/a.c" } }), none, &scope).empty());
	CHECK(check_request("workspace.read", Json::object({ { "path", "src/a.c" } }), wsonly, &scope).empty());
	CHECK(!check_request("workspace.write", Json::object({ { "path", "../x" } }), wsonly, &scope).empty());
	CHECK(!check_request("process.spawn", Json::object(), wsonly, &scope).empty());
	CHECK(check_request("process.spawn", Json::object(), { "process:spawn" }, &scope).empty());
	CHECK(!check_request("secrets.get", Json::object(), none, &scope).empty());
	CHECK(!check_request("ai.send", Json::object(), none, &scope).empty());
	CHECK(check_request("ai.send", Json::object(), { "ai:sessions" }, &scope).empty());
	// a command: the plugin's own, or any with the permission `commands`
	auto command = [](const char* id) { return Json::object({ { "plugin", "acme.x" }, { "command", id } }); };
	CHECK(check_request("commands.execute", command("acme.x.run"), none, &scope).empty());
	CHECK(check_request("commands.execute", command("file.save"), none, &scope).find("commands") != std::string::npos);
	CHECK(!check_request("commands.execute", command("acme.xy.run"), any, &scope).empty()); // another plugin's
	CHECK(!check_request("commands.execute", Json::object({ { "command", "acme.x.run" } }), none, &scope).empty()); // nobody's
	CHECK(check_request("commands.execute", command("file.save"), { "commands" }, &scope).empty());
	CHECK(!check_request("ai.tools.register", Json::object(), none, &scope).empty());
	CHECK(check_request("ai.tools.register", Json::object(), { "ai:sessions" }, &scope).empty());
	CHECK(!check_request("fs.delete_everything", Json::object(), any, &scope).empty());
	CHECK(find_method("log.write") && !find_method("log.write")->waits);
	CHECK(find_method("ui.quickpick") && find_method("ui.quickpick")->waits);

	const std::string state = R"({ "acme.tools": { "enabled": true, "version": "1.2.0", "granted": ["fs:workspace", "bogus", "network:api.x.com"], "source": "index" },
		"acme.off": { "enabled": false, "granted": ["fs:any"] } })";
	const Grant g = read_grant(state, "acme.tools");
	CHECK(g.found && g.enabled && g.granted.size() == 2 && g.source == "index" && g.version == "1.2.0");
	CHECK(read_grant(state, "acme.off").found && !read_grant(state, "acme.off").enabled);
	CHECK(!read_grant(state, "acme.none").found && !read_grant("not json", "acme.tools").found);
	CHECK(valid_permission("network:api.github.com") && valid_permission("fs:workspace") && valid_permission("commands") && !valid_permission("fs:root") && !valid_permission("network:"));
	CHECK(valid_plugin_id("acme.docker-tools") && !valid_plugin_id("Acme.x") && !valid_plugin_id("acme") && !valid_plugin_id(".x.y") && !valid_plugin_id("a b.c"));
	CHECK(command_owned_by("acme.x.run", "acme.x") && !command_owned_by("acme.xy.run", "acme.x") && !command_owned_by("acme.x", "acme.x")
		&& !command_owned_by("file.save", "acme.x"));

	using C = CrashWindow::Clock;
	CrashWindow w;
	const C::time_point t0 = C::now();
	CHECK(!w.crashed(t0));
	CHECK(!w.crashed(t0 + std::chrono::minutes(1)));
	CHECK(!w.crashed(t0 + std::chrono::minutes(7))); // the first one is older than 5 minutes
	CHECK(!w.crashed(t0 + std::chrono::minutes(8)));
	CHECK(!w.crashed(t0 + std::chrono::minutes(9))); // 7, 8, 9: the third restart within 5 minutes
	CHECK(w.crashed(t0 + std::chrono::minutes(10))); // the next one is one too many
	CHECK(w.recent(t0 + std::chrono::minutes(20)) == 0);

	const Json req = rpc_request(3, "a.b", Json::object());
	CHECK(req["jsonrpc"].as_string() == "2.0" && req["id"].as_int() == 3 && req["method"].as_string() == "a.b");
	CHECK(rpc_error(Json(4), kErrDenied, "no")["error"]["code"].as_int() == kErrDenied);
	CHECK(!rpc_notification("x", Json::object()).has("id"));
}

} // namespace

int main() {
	std::error_code ec;
	g_root = fs::temp_directory_path(ec) / ("odin-plugin-host-tests-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
	fs::create_directories(g_root, ec);
	test_protocol();
	test_sandbox();
	test_bytecode();
	test_surface();
	test_files();
	test_tasks();
	test_budgets();
	test_host_permissions();
	test_editor_checks();
	fs::remove_all(g_root, ec);
	std::printf("%d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
