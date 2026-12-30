#include "plugin_host/lua_plugin.hpp"

#include "plugin_host/host.hpp"
#include "plugins/host_protocol.hpp"

// Lua is compiled as C++ (cmake/plugin_host.cmake): its headers are included as they are, its
// errors are C++ exceptions, so a lua_error through these C++ frames runs their destructors
#include "lauxlib.h"
#include "lua.h"
#include "lualib.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iterator>
#include <limits>
#include <sstream>

namespace ed::plugin_host {

void allow_hooks(lua_State* L); // lua_internals.cpp

namespace {

constexpr int kHookEvery = 200;  // instructions between two looks at the budget
constexpr int kHookMask = LUA_MASKCOUNT | LUA_MASKCALL;
constexpr unsigned kCallsEvery = 16;           // function calls between two looks (each may be long in C)
constexpr size_t kMaxMessage = 16u << 20;      // what one call may send, as JSON (about)
constexpr size_t kMaxSource = 8u << 20;        // a .lua file
constexpr size_t kMaxLogLine = 16u << 10;
constexpr size_t kMaxRegistered = 1000;        // commands, tools, handlers, timers: each
constexpr size_t kMaxName = 200;
constexpr double kNotifyBurst = 1000, kNotifyPerSecond = 200;
constexpr int kMaxDepth = 64;    // nesting of tables sent either way

fs::path u8path(std::string_view s) {
	return fs::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

std::string path_text(const fs::path& p) {
	const std::u8string s = p.generic_u8string();
	return std::string(s.begin(), s.end());
}

bool read_file(const fs::path& path, std::string& out) {
	std::error_code ec;
	if (!fs::is_regular_file(path, ec) || fs::file_size(path, ec) > kMaxSource || ec) return false;
	std::ifstream in(path, std::ios::binary);
	if (!in) return false;
	out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
	return true;
}

bool within(const fs::path& inner, const fs::path& outer) {
	auto i = inner.begin();
	for (auto o = outer.begin(); o != outer.end(); ++o, ++i) {
		if (o->empty() && std::next(o) == outer.end()) break;
		if (i == inner.end() || *i != *o) return false;
	}
	return true;
}

fs::path solid(const fs::path& p) {
	std::error_code ec;
	fs::path out = fs::weakly_canonical(p, ec);
	return ec ? p.lexically_normal() : out;
}

// a value as text without running Lua (an error object, a log line's non-string part)
std::string describe(lua_State* L, int index) {
	switch (lua_type(L, index)) {
	case LUA_TSTRING: {
		size_t n = 0;
		const char* s = lua_tolstring(L, index, &n);
		return std::string(s, n);
	}
	case LUA_TNUMBER: {
		if (lua_isinteger(L, index)) return std::to_string(lua_tointeger(L, index));
		std::ostringstream o;
		o << lua_tonumber(L, index);
		return o.str();
	}
	case LUA_TBOOLEAN: return lua_toboolean(L, index) ? "true" : "false";
	case LUA_TNIL: return "nil";
	default: return std::string("(a ") + lua_typename(L, lua_type(L, index)) + " value)";
	}
}

// `left`: what may still be sent. A table held in many places is written once per place, so a small
// heap could make an endless document ({t, t} of {t, t} of ...).
Json to_json(lua_State* L, int index, std::string& error, int depth, size_t& left) {
	index = lua_absindex(L, index);
	size_t cost = 64;
	if (lua_type(L, index) == LUA_TSTRING) cost += lua_rawlen(L, index);
	if (cost > left) {
		error = "too much to send to the editor in one call";
		return Json();
	}
	left -= cost;
	switch (lua_type(L, index)) {
	case LUA_TNIL:
	case LUA_TNONE: return Json();
	case LUA_TBOOLEAN: return Json(lua_toboolean(L, index) != 0);
	case LUA_TNUMBER: {
		if (lua_isinteger(L, index)) return Json(static_cast<long long>(lua_tointeger(L, index)));
		const double d = lua_tonumber(L, index);
		return std::isfinite(d) ? Json(d) : Json();
	}
	case LUA_TSTRING: {
		size_t n = 0;
		const char* s = lua_tolstring(L, index, &n);
		return Json(std::string(s, n));
	}
	case LUA_TTABLE: {
		if (depth >= kMaxDepth) {
			error = "a table nested too deep (or a cycle)";
			return Json();
		}
		if (!lua_checkstack(L, 4)) {
			error = "out of stack";
			return Json();
		}
		const lua_Unsigned n = lua_rawlen(L, index);
		size_t keys = 0;
		bool all_positive_ints = true;
		lua_pushnil(L);
		while (lua_next(L, index) != 0) {
			++keys;
			if (!lua_isinteger(L, -2) || lua_tointeger(L, -2) < 1 || static_cast<lua_Unsigned>(lua_tointeger(L, -2)) > n) all_positive_ints = false;
			lua_pop(L, 1);
		}
		if (keys > 0 && all_positive_ints && keys == n) {
			Json array = Json::array();
			for (lua_Unsigned i = 1; i <= n; ++i) {
				lua_rawgeti(L, index, static_cast<lua_Integer>(i));
				array.push(to_json(L, -1, error, depth + 1, left));
				lua_pop(L, 1);
				if (!error.empty()) return Json();
			}
			return array;
		}
		Json object = Json::object();
		lua_pushnil(L);
		while (lua_next(L, index) != 0) {
			std::string key;
			if (lua_type(L, -2) == LUA_TSTRING) {
				const size_t n = lua_rawlen(L, -2);
				if (n > left) {
					lua_pop(L, 2);
					error = "too much to send to the editor in one call";
					return Json();
				}
				left -= n;
				key = describe(L, -2);
			}
			else if (lua_isinteger(L, -2)) key = std::to_string(lua_tointeger(L, -2));
			else {
				lua_pop(L, 2);
				error = "a table key that is not a string or an integer";
				return Json();
			}
			Json value = to_json(L, -1, error, depth + 1, left);
			lua_pop(L, 1);
			if (!error.empty()) {
				lua_pop(L, 1);
				return Json();
			}
			object.set(std::move(key), std::move(value));
		}
		return object;
	}
	default:
		error = std::string("a ") + lua_typename(L, lua_type(L, index)) + " cannot be sent to the editor";
		return Json();
	}
}

} // namespace

// ---- JSON <-> Lua ----

Json lua_to_json(lua_State* L, int index, std::string& error, int depth) {
	size_t left = kMaxMessage;
	return to_json(L, index, error, depth, left);
}

void push_json(lua_State* L, const Json& value, int depth) {
	if (depth >= kMaxDepth || !lua_checkstack(L, 3)) {
		lua_pushnil(L);
		return;
	}
	switch (value.type()) {
	case Json::Type::Null: lua_pushnil(L); break;
	case Json::Type::Bool: lua_pushboolean(L, value.as_bool()); break;
	case Json::Type::Number: {
		const double d = value.as_number();
		if (std::floor(d) == d && std::fabs(d) < 9007199254740992.0) lua_pushinteger(L, static_cast<lua_Integer>(d));
		else lua_pushnumber(L, d);
		break;
	}
	case Json::Type::String: lua_pushlstring(L, value.as_string().data(), value.as_string().size()); break;
	case Json::Type::Array: {
		lua_createtable(L, static_cast<int>(value.size()), 0);
		lua_Integer i = 1;
		for (const Json& item : value.items()) {
			push_json(L, item, depth + 1);
			lua_rawseti(L, -2, i++);
		}
		break;
	}
	case Json::Type::Object: {
		lua_createtable(L, 0, static_cast<int>(value.size()));
		for (const auto& [key, item] : value.members()) {
			lua_pushlstring(L, key.data(), key.size());
			push_json(L, item, depth + 1);
			lua_rawset(L, -3);
		}
		break;
	}
	}
}

// ---- the odin.* functions and the sandbox ----

// how a Lua call maps to a host-to-editor method
struct Binding {
	const char* table; // "workspace", "ui.status"...
	const char* name;  // "read"
	const char* method;
	const char* args;  // "*": one table = the params; else positional names ("path,text"); "opts" merges a table
};

const Binding kBindings[] = {
	{ "commands", "execute", "commands.execute", "command,args" },
	{ "workspace", "folders", "workspace.folders", "" },
	{ "workspace", "read", "workspace.read", "path" },
	{ "workspace", "write", "workspace.write", "path,text" },
	{ "workspace", "watch", "workspace.watch", "glob" },
	{ "workspace", "find", "workspace.find", "glob,opts" },
	{ "workspace", "search", "workspace.search", "query,opts" },
	{ "editor", "active", "editor.active", "*" },
	{ "editor", "selections", "editor.selections", "" },
	{ "editor", "edit", "editor.edit", "*" },
	{ "editor", "decorate", "editor.decorate", "*" },
	{ "editor", "diagnostics", "editor.diagnostics", "*" },
	{ "ui.status", "set", "ui.status.set", "*" },
	{ "ui.status", "clear", "ui.status.clear", "id" },
	{ "ui.title", "set", "ui.title.set", "*" },
	{ "ui.title", "clear", "ui.title.clear", "id" },
	{ "ui.sidebar", "set", "ui.sidebar.set", "*" },
	{ "ui.sidebar", "clear", "ui.sidebar.clear", "id" },
	{ "ui.modal", "open", "ui.modal.open", "*" },
	{ "ui.modal", "close", "ui.modal.close", "id" },
	{ "ui", "quickpick", "ui.quickpick", "items,opts" },
	{ "ui", "input", "ui.input", "prompt,opts" },
	{ "ui", "toast", "ui.toast", "text,kind" },
	{ "ui.inbox", "add", "ui.inbox.add", "*" },
	{ "config", "get", "config.get", "key" },
	{ "config", "set", "config.set", "key,value" },
	{ "secrets", "get", "secrets.get", "key" },
	{ "secrets", "set", "secrets.set", "key,value" },
	{ "secrets", "delete", "secrets.delete", "key" },
	{ "process", "spawn", "process.spawn", "*" },
	{ "process", "kill", "process.kill", "pid" },
	{ "http", "request", "http.request", "*" },
	{ "ai.tools", "unregister", "ai.tools.unregister", "name" },
	{ "ai", "send", "ai.send", "*" },
	{ "ai", "activity", "ai.activity", "*" },
	{ "ai", "delegate", "ai.delegate", "*" },
};

struct Api {
	// the params of a binding from the call's arguments
	static Json params(lua_State* L, const Binding& b) {
		Json p = Json::object();
		std::string error;
		const std::string_view spec = b.args;
		if (spec == "*") {
			if (lua_type(L, 1) == LUA_TTABLE) {
				Json t = lua_to_json(L, 1, error);
				if (!error.empty()) luaL_error(L, "odin.%s.%s: %s", b.table, b.name, error.c_str());
				if (t.is_object()) p = std::move(t);
				else if (t.is_array()) luaL_error(L, "odin.%s.%s expects a table of named fields", b.table, b.name);
			} else if (!lua_isnoneornil(L, 1)) {
				luaL_error(L, "odin.%s.%s expects a table", b.table, b.name);
			}
			return p;
		}
		int arg = 1;
		size_t at = 0;
		while (at < spec.size()) {
			const size_t comma = std::min(spec.find(',', at), spec.size());
			const std::string name(spec.substr(at, comma - at));
			at = comma + 1;
			if (name.empty()) continue;
			const int i = arg++;
			if (lua_isnoneornil(L, i)) continue;
			Json v = lua_to_json(L, i, error);
			if (!error.empty()) luaL_error(L, "odin.%s.%s: %s", b.table, b.name, error.c_str());
			if (name == "opts" && v.is_object()) {
				for (const auto& [k, value] : v.members()) p.set(k, value);
			} else {
				p.set(name, std::move(v));
			}
		}
		return p;
	}

	static int call_done(lua_State* L, int, lua_KContext) {
		// resumed with: ok, value-or-message
		if (!lua_toboolean(L, -2)) return lua_error(L);
		return 1;
	}

	// a call that waits for the editor's answer (yields the task)
	static int wait_for(lua_State* L, const char* method, Json params) {
		LuaPlugin* self = LuaPlugin::of(L);
		LuaPlugin::Task* task = self->task_of(L);
		if (!task || !lua_isyieldable(L))
			return luaL_error(L, "%s waits for the editor: call it from a handler (the main chunk, a command, an event, a timer), not from a coroutine of your own or a metamethod", method);
		const long long id = self->host_.request(*self, method, std::move(params));
		task->waiting_call = id;
		self->calls_[id] = task;
		return lua_yieldk(L, 0, 0, &Api::call_done);
	}

	static int call(lua_State* L) {
		const auto* b = static_cast<const Binding*>(lua_touserdata(L, lua_upvalueindex(1)));
		LuaPlugin* self = LuaPlugin::of(L);
		Json p = params(L, *b);
		p.set("plugin", self->id_);
		if (const std::string why = plugins::check_request(b->method, p, self->granted_, nullptr); !why.empty())
			return luaL_error(L, "%s denied: %s", b->method, why.c_str());
		const plugins::MethodInfo* m = plugins::find_method(b->method);
		if (m && !m->waits) {
			if (!self->may_notify()) return luaL_error(L, "%s: too many calls (at most %d a second)", b->method, static_cast<int>(kNotifyPerSecond));
			self->host_.notify(b->method, std::move(p));
			return 0;
		}
		return wait_for(L, b->method, std::move(p));
	}

	// odin.commands.register(id, fn [, { title = "..." }])
	static int register_command(lua_State* L) {
		LuaPlugin* self = LuaPlugin::of(L);
		const char* id = luaL_checkstring(L, 1);
		luaL_checktype(L, 2, LUA_TFUNCTION);
		if (!plugins::command_owned_by(id, self->id_))
			return luaL_error(L, "odin.commands.register: '%s' must start with the plugin's id and a dot ('%s.')", id, self->id_.c_str());
		if (std::strlen(id) > kMaxName + self->id_.size() || (self->commands_.size() >= kMaxRegistered && !self->commands_.count(id)))
			return luaL_error(L, "odin.commands.register: too many commands, or an id too long");
		std::string title;
		if (lua_type(L, 3) == LUA_TTABLE) {
			lua_getfield(L, 3, "title");
			if (lua_type(L, -1) == LUA_TSTRING) title = lua_tostring(L, -1);
			lua_pop(L, 1);
		} else if (lua_type(L, 3) == LUA_TSTRING) {
			title = lua_tostring(L, 3);
		}
		lua_pushvalue(L, 2);
		const int ref = luaL_ref(L, LUA_REGISTRYINDEX);
		if (auto it = self->commands_.find(id); it != self->commands_.end()) luaL_unref(L, LUA_REGISTRYINDEX, it->second);
		self->commands_[id] = ref;
		Json p = Json::object({ { "plugin", self->id_ }, { "command", std::string(id) } });
		if (!title.empty()) p.set("title", title);
		self->host_.notify("commands.register", std::move(p));
		return 0;
	}

	// odin.ai.tools.register{ name, description, input_schema, handler = fn(args) -> result }
	static int register_tool(lua_State* L) {
		LuaPlugin* self = LuaPlugin::of(L);
		luaL_checktype(L, 1, LUA_TTABLE);
		lua_getfield(L, 1, "name");
		const char* name = lua_tostring(L, -1);
		if (!name || !*name) return luaL_error(L, "odin.ai.tools.register: a name is needed");
		if (const std::string why = plugins::check_request("ai.tools.register", Json::object(), self->granted_, nullptr); !why.empty())
			return luaL_error(L, "ai.tools.register denied: %s", why.c_str());
		const std::string tool = name;
		if (tool.size() > kMaxName || (self->tools_.size() >= kMaxRegistered && !self->tools_.count(tool)))
			return luaL_error(L, "odin.ai.tools.register: too many tools, or a name too long");
		lua_pop(L, 1);
		lua_getfield(L, 1, "handler");
		if (lua_type(L, -1) != LUA_TFUNCTION) return luaL_error(L, "odin.ai.tools.register: a handler function is needed");
		const int ref = luaL_ref(L, LUA_REGISTRYINDEX);
		if (auto it = self->tools_.find(tool); it != self->tools_.end()) luaL_unref(L, LUA_REGISTRYINDEX, it->second);
		self->tools_[tool] = ref;
		// the description without the function
		lua_pushnil(L);
		lua_setfield(L, 1, "handler");
		std::string error;
		Json p = lua_to_json(L, 1, error);
		if (!error.empty()) return luaL_error(L, "odin.ai.tools.register: %s", error.c_str());
		if (!p.is_object()) p = Json::object();
		return wait_for(L, "ai.tools.register", std::move(p));
	}

	// odin.events.on(kind, fn) -> handle
	static int on(lua_State* L) {
		LuaPlugin* self = LuaPlugin::of(L);
		const char* kind = luaL_checkstring(L, 1);
		luaL_checktype(L, 2, LUA_TFUNCTION);
		size_t count = 0;
		for (const auto& [k, list] : self->handlers_) count += list.size();
		if (std::strlen(kind) > kMaxName || count >= kMaxRegistered || (self->handlers_.size() >= kMaxRegistered && !self->handlers_.count(kind)))
			return luaL_error(L, "odin.events.on: too many handlers, or a kind too long");
		lua_pushvalue(L, 2);
		const int ref = luaL_ref(L, LUA_REGISTRYINDEX);
		const long long handle = self->next_handle_++;
		self->handlers_[kind].emplace_back(handle, ref);
		lua_pushinteger(L, handle);
		return 1;
	}

	static int off(lua_State* L) {
		LuaPlugin* self = LuaPlugin::of(L);
		const lua_Integer handle = luaL_checkinteger(L, 1);
		for (auto& [kind, list] : self->handlers_) {
			for (auto it = list.begin(); it != list.end(); ++it) {
				if (it->first != handle) continue;
				luaL_unref(L, LUA_REGISTRYINDEX, it->second);
				list.erase(it);
				lua_pushboolean(L, 1);
				return 1;
			}
		}
		lua_pushboolean(L, 0);
		return 1;
	}

	static std::string join_args(lua_State* L) {
		std::string text;
		const int n = lua_gettop(L);
		for (int i = 1; i <= n; ++i) {
			if (i > 1) text += ' ';
			size_t len = 0;
			const char* s = luaL_tolstring(L, i, &len); // __tostring runs here, inside the plugin's slice
			if (text.size() < kMaxLogLine) text.append(s, std::min(len, kMaxLogLine - text.size()));
			lua_pop(L, 1);
		}
		if (text.size() >= kMaxLogLine) text += "\xE2\x80\xA6"; // …
		return text;
	}

	static int log(lua_State* L) {
		LuaPlugin* self = LuaPlugin::of(L);
		const char* level = lua_tostring(L, lua_upvalueindex(1));
		const std::string text = join_args(L);
		if (self->may_notify()) {
			self->log_dropped_ = false;
			self->host_.log(self->id_, level ? level : "info", text);
		} else if (!self->log_dropped_) { // a loop that logs does not flood the editor, and says so once
			self->log_dropped_ = true;
			self->host_.log(self->id_, "warn", "too many log lines: some are not shown");
		}
		return 0;
	}

	static int timer(lua_State* L, bool repeat) {
		LuaPlugin* self = LuaPlugin::of(L);
		const lua_Integer ms = luaL_checkinteger(L, 1);
		luaL_checktype(L, 2, LUA_TFUNCTION);
		if (ms < (repeat ? 50 : 0)) return luaL_error(L, "odin.timer.%s: at least %d ms", repeat ? "every" : "after", repeat ? 50 : 0);
		if (self->timers_.size() >= kMaxRegistered) return luaL_error(L, "odin.timer: too many timers");
		lua_pushvalue(L, 2);
		const int ref = luaL_ref(L, LUA_REGISTRYINDEX);
		lua_pushinteger(L, self->add_timer(static_cast<int>(std::min<lua_Integer>(ms, 24LL * 3600 * 1000)), ref, nullptr, repeat));
		return 1;
	}
	static int after(lua_State* L) { return timer(L, false); }
	static int every(lua_State* L) { return timer(L, true); }

	static int cancel(lua_State* L) {
		LuaPlugin* self = LuaPlugin::of(L);
		const lua_Integer id = luaL_checkinteger(L, 1);
		auto it = self->timers_.find(id);
		if (it == self->timers_.end() || it->second.sleeper) {
			lua_pushboolean(L, 0);
			return 1;
		}
		luaL_unref(L, LUA_REGISTRYINDEX, it->second.fn);
		self->timers_.erase(it);
		lua_pushboolean(L, 1);
		return 1;
	}

	// odin.time(): Unix seconds with milliseconds (no os library in the sandbox)
	static int time(lua_State* L) {
		const auto now = std::chrono::system_clock::now().time_since_epoch();
		lua_pushnumber(L, static_cast<lua_Number>(std::chrono::duration_cast<std::chrono::milliseconds>(now).count()) / 1000.0);
		return 1;
	}

	// odin.date([format [, time]]): strftime with the conversions every platform has
	static int date(lua_State* L) {
		const std::string format = luaL_optstring(L, 1, "%Y-%m-%d %H:%M:%S");
		const lua_Number when = luaL_optnumber(L, 2, -1);
		if (format.size() > 200) return luaL_error(L, "odin.date: the format is too long");
		for (size_t i = 0; i < format.size(); ++i) {
			if (format[i] != '%') continue;
			if (++i >= format.size() || !std::strchr("aAbBcdHIjmMpSUwWxXyYZ%", format[i]))
				return luaL_error(L, "odin.date: '%%%c' is not a conversion plugins can use", i < format.size() ? format[i] : ' ');
		}
		const std::time_t t = when < 0 ? std::time(nullptr) : static_cast<std::time_t>(when);
		std::tm tm{};
#ifdef _WIN32
		localtime_s(&tm, &t);
#else
		localtime_r(&t, &tm);
#endif
		char buf[512];
		const size_t n = std::strftime(buf, sizeof(buf), format.c_str(), &tm);
		lua_pushlstring(L, buf, n);
		return 1;
	}

	static int sleep_done(lua_State*, int, lua_KContext) { return 0; }

	// odin.sleep(ms): the task waits, the rest of the host goes on
	static int sleep(lua_State* L) {
		LuaPlugin* self = LuaPlugin::of(L);
		const lua_Integer ms = luaL_checkinteger(L, 1);
		LuaPlugin::Task* task = self->task_of(L);
		if (!task || !lua_isyieldable(L)) return luaL_error(L, "odin.sleep: call it from a handler, not from a coroutine of your own");
		task->waiting_timer = self->add_timer(static_cast<int>(std::clamp<lua_Integer>(ms, 0, 24LL * 3600 * 1000)), LUA_NOREF, task, false);
		return lua_yieldk(L, 0, 0, &Api::sleep_done);
	}

	// require("name") / require("a.b"): a .lua file of the plugin's folder (name.lua or name/init.lua), text only
	static int require_done(lua_State* L, int, lua_KContext) {
		// stack: name, loaded, result
		if (lua_isnil(L, -1)) {
			lua_pop(L, 1);
			lua_pushboolean(L, 1);
		}
		lua_pushvalue(L, -1);
		lua_setfield(L, 2, lua_tostring(L, 1));
		return 1;
	}

	static int require(lua_State* L) {
		LuaPlugin* self = LuaPlugin::of(L);
		const std::string name = luaL_checkstring(L, 1);
		lua_settop(L, 1);
		lua_getfield(L, LUA_REGISTRYINDEX, "odin.loaded");
		lua_getfield(L, 2, name.c_str());
		if (!lua_isnil(L, -1)) return 1;
		lua_pop(L, 1);
		bool ok = !name.empty() && name.front() != '.' && name.back() != '.' && name.find("..") == std::string::npos;
		for (char c : name) ok = ok && (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '.' || c == '-');
		if (!ok) return luaL_error(L, "require '%s': a module name is letters, digits, '_', '-' and dots (its folder's files only)", name.c_str());
		std::string rel = name;
		std::replace(rel.begin(), rel.end(), '.', '/');
		const fs::path base = solid(self->dir_);
		fs::path file;
		for (const std::string& candidate : { rel + ".lua", rel + "/init.lua" }) {
			const fs::path p = solid(base / u8path(candidate));
			std::error_code ec;
			if (within(p, base) && fs::is_regular_file(p, ec)) {
				file = p;
				break;
			}
		}
		if (file.empty()) return luaL_error(L, "require '%s': no %s.lua in the plugin's folder (only its own modules can be required)", name.c_str(), rel.c_str());
		std::string text;
		if (!read_file(file, text)) return luaL_error(L, "require '%s': cannot read it", name.c_str());
		const std::string chunk = "@" + rel + ".lua";
		if (luaL_loadbufferx(L, text.data(), text.size(), chunk.c_str(), "t") != LUA_OK) return lua_error(L);
		lua_pushstring(L, name.c_str());
		lua_callk(L, 1, 1, 0, &Api::require_done);
		return require_done(L, LUA_OK, 0);
	}

	// load(text [, chunkname [, mode [, env]]]): text chunks only (never bytecode)
	static int load(lua_State* L) {
		size_t len = 0;
		const char* text = lua_tolstring(L, 1, &len);
		if (!text || lua_type(L, 1) != LUA_TSTRING) {
			lua_pushnil(L);
			lua_pushliteral(L, "load: only a string of Lua source is accepted");
			return 2;
		}
		const char* name = luaL_optstring(L, 2, "=(load)");
		const int env = !lua_isnone(L, 4) ? 4 : 0;
		if (luaL_loadbufferx(L, text, len, name, "t") != LUA_OK) {
			lua_pushnil(L);
			lua_insert(L, -2);
			return 2;
		}
		if (env) {
			lua_pushvalue(L, env);
			if (!lua_setupvalue(L, -2, 1)) lua_pop(L, 1);
		}
		return 1;
	}

	// setmetatable without finalizers: Lua runs a __gc with hooks off, where no budget reaches it (it
	// marks an object for finalization here only, a __gc added to the metatable later does nothing)
	static int setmetatable(lua_State* L) {
		const int t = lua_type(L, 2);
		luaL_checktype(L, 1, LUA_TTABLE);
		luaL_argexpected(L, t == LUA_TNIL || t == LUA_TTABLE, 2, "nil or table");
		if (luaL_getmetafield(L, 1, "__metatable") != LUA_TNIL) return luaL_error(L, "cannot change a protected metatable");
		if (t == LUA_TTABLE) {
			lua_pushliteral(L, "__gc");
			if (lua_rawget(L, 2) != LUA_TNIL) return luaL_error(L, "__gc is not available to plugins");
		}
		lua_settop(L, 2);
		lua_setmetatable(L, 1);
		return 1;
	}

	// coroutine.resume / wrap / close: lcorolib's, with the coroutine that runs known to the budget and
	// the host's own tasks out of reach (one resumed by the plugin would take a forged answer)
	static lua_State* own_coroutine(lua_State* L) {
		lua_State* co = lua_tothread(L, 1);
		luaL_argexpected(L, co, 1, "coroutine");
		if (LuaPlugin::of(L)->task_of(co)) luaL_error(L, "a handler's coroutine belongs to Odin: only your own can be resumed or closed");
		return co;
	}

	static int resume_in(lua_State* L, lua_State* co, int narg) {
		if (!lua_checkstack(co, narg)) {
			lua_pushliteral(L, "too many arguments to resume");
			return -1;
		}
		lua_xmove(L, co, narg);
		LuaPlugin* self = LuaPlugin::of(L);
		int nres = 0;
		self->active_ = co;
		const int status = lua_resume(co, L, narg, &nres);
		self->active_ = L;
		if (status != LUA_OK && status != LUA_YIELD) {
			lua_xmove(co, L, 1);
			return -1;
		}
		if (!lua_checkstack(L, nres + 1)) {
			lua_pop(co, nres);
			lua_pushliteral(L, "too many results to resume");
			return -1;
		}
		lua_xmove(co, L, nres);
		return nres;
	}

	static int close_in(lua_State* L, lua_State* co) {
		LuaPlugin* self = LuaPlugin::of(L);
		self->active_ = co;
		const int status = lua_closethread(co, L);
		self->active_ = L;
		return status;
	}

	static int co_resume(lua_State* L) {
		lua_State* co = own_coroutine(L);
		const int r = resume_in(L, co, lua_gettop(L) - 1);
		lua_pushboolean(L, r >= 0);
		lua_insert(L, r < 0 ? -2 : -(r + 1));
		return r < 0 ? 2 : r + 1;
	}

	static int co_wrapped(lua_State* L) {
		lua_State* co = lua_tothread(L, lua_upvalueindex(1));
		const int r = resume_in(L, co, lua_gettop(L));
		if (r >= 0) return r;
		int status = lua_status(co);
		if (status != LUA_OK && status != LUA_YIELD) {
			status = close_in(L, co);
			lua_xmove(co, L, 1);
		}
		if (status != LUA_ERRMEM && lua_type(L, -1) == LUA_TSTRING) {
			luaL_where(L, 1);
			lua_insert(L, -2);
			lua_concat(L, 2);
		}
		return lua_error(L);
	}

	static int co_wrap(lua_State* L) {
		luaL_checktype(L, 1, LUA_TFUNCTION);
		lua_State* co = lua_newthread(L);
		lua_pushvalue(L, 1);
		lua_xmove(L, co, 1);
		lua_pushcclosure(L, &co_wrapped, 1);
		return 1;
	}

	static int co_close(lua_State* L) {
		lua_State* co = own_coroutine(L);
		lua_Debug ar;
		const bool suspended = lua_status(co) == LUA_YIELD || (lua_status(co) == LUA_OK && !lua_getstack(co, 0, &ar));
		const bool dead = lua_status(co) != LUA_OK && lua_status(co) != LUA_YIELD;
		if (co == L || (!suspended && !dead)) return luaL_error(L, "cannot close a running coroutine");
		const int status = close_in(L, co);
		lua_pushboolean(L, status == LUA_OK);
		if (status == LUA_OK) return 1;
		lua_xmove(co, L, 1);
		return 2;
	}

	static int collectgarbage(lua_State* L) {
		const std::string what = luaL_optstring(L, 1, "collect");
		if (what == "count") {
			const int k = lua_gc(L, LUA_GCCOUNT);
			const int b = lua_gc(L, LUA_GCCOUNTB);
			lua_pushnumber(L, static_cast<lua_Number>(k) + static_cast<lua_Number>(b) / 1024);
			return 1;
		}
		if (what == "collect") {
			lua_gc(L, LUA_GCCOLLECT);
			lua_pushinteger(L, 0);
			return 1;
		}
		if (what == "step") {
			lua_pushboolean(L, lua_gc(L, LUA_GCSTEP, static_cast<int>(luaL_optinteger(L, 2, 0))));
			return 1;
		}
		if (what == "isrunning") {
			lua_pushboolean(L, lua_gc(L, LUA_GCISRUNNING));
			return 1;
		}
		return luaL_error(L, "collectgarbage('%s') is not available to plugins", what.c_str());
	}
};

LuaPlugin* LuaPlugin::of(lua_State* L) { return *static_cast<LuaPlugin**>(lua_getextraspace(L)); }

void* LuaPlugin::allocate(void* ud, void* ptr, size_t osize, size_t nsize) {
	auto* self = static_cast<LuaPlugin*>(ud);
	if (!ptr) osize = 0; // osize is then the kind of object
	if (nsize == 0) {
		std::free(ptr);
		self->used_ -= std::min(self->used_, osize);
		return nullptr;
	}
	if (nsize > osize && self->enforce_ && self->used_ + (nsize - osize) > self->limits_.memory) {
		self->memory_hit_ = true;
		return nullptr;
	}
	void* p = std::realloc(ptr, nsize);
	if (!p) return nullptr;
	self->used_ = self->used_ - std::min(self->used_, osize) + nsize;
	return p;
}

LuaPlugin* LuaPlugin::running_ = nullptr;

void LuaPlugin::check_budget(lua_State* L) {
	if (poison_.empty()) {
		const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - slice_start_).count();
		if (memory_hit_) poison(L, "memory limit exceeded (" + std::to_string(limits_.memory >> 20) + " MB)");
		else if (limits_.time_ms > 0 && elapsed > limits_.time_ms) poison(L, "time budget exceeded (" + std::to_string(limits_.time_ms) + " ms without waiting)");
		else if (limits_.instructions > 0 && slice_instructions_ > limits_.instructions)
			poison(L, "instruction budget exceeded (" + std::to_string(limits_.instructions) + " instructions without waiting)");
		else return;
	}
	allow_hooks(L); // what runs before the error is caught (a message handler) is under the hook too
	luaL_error(L, "%s", poison_.c_str());
}

void LuaPlugin::hook(lua_State* L, lua_Debug* ar) {
	LuaPlugin* self = of(L);
	if (ar->event == LUA_HOOKCOUNT) self->slice_instructions_ += kHookEvery;
	else if (self->poison_.empty() && ++self->calls_seen_ < kCallsEvery) return;
	self->calls_seen_ = 0;
	self->check_budget(L);
}

void LuaPlugin::poison(lua_State* L, std::string reason) {
	poison_ = std::move(reason);
	// from now on every instruction errors: a pcall around the loop cannot keep it going
	lua_sethook(L, &LuaPlugin::hook, kHookMask, 1);
	if (current_ && current_->co != L) lua_sethook(current_->co, &LuaPlugin::hook, kHookMask, 1);
	if (L_ && L_ != L) lua_sethook(L_, &LuaPlugin::hook, kHookMask, 1);
}

bool LuaPlugin::may_notify() {
	const auto now = Clock::now();
	if (notify_refill_ == Clock::time_point{}) notify_tokens_ = kNotifyBurst;
	else notify_tokens_ = std::min(kNotifyBurst, notify_tokens_ + std::chrono::duration<double>(now - notify_refill_).count() * kNotifyPerSecond);
	notify_refill_ = now;
	if (notify_tokens_ < 1) return false;
	notify_tokens_ -= 1;
	return true;
}

LuaPlugin::LuaPlugin(Host& host, std::string id, fs::path dir, std::string main, std::vector<std::string> granted, Json settings, Limits limits)
	: host_(host), id_(std::move(id)), dir_(std::move(dir)), main_(std::move(main)), granted_(std::move(granted)), settings_(std::move(settings)),
	  limits_(limits) {}

LuaPlugin::~LuaPlugin() {
	if (!L_) return;
	// no Lua runs in lua_close: plugins have no finalizers (Api::setmetatable)
	enforce_ = false;
	lua_close(L_);
	L_ = nullptr;
}

bool LuaPlugin::create_state(std::string& error) {
	L_ = lua_newstate(&LuaPlugin::allocate, this);
	if (!L_) {
		error = "cannot create a Lua state";
		return false;
	}
	*static_cast<LuaPlugin**>(lua_getextraspace(L_)) = this; // threads copy it
	lua_sethook(L_, &LuaPlugin::hook, kHookMask, kHookEvery);
	lua_setwarnf(L_, [](void* ud, const char* msg, int) {
		auto* self = static_cast<LuaPlugin*>(ud);
		self->host_.log(self->id_, "warn", msg ? msg : "");
	}, this);
	install_sandbox();
	install_api();
	return true;
}

void LuaPlugin::install_sandbox() {
	lua_State* L = L_;
	// the safe libraries only (io, os, package, debug are not even compiled in: cmake/plugin_host.cmake)
	luaL_requiref(L, LUA_GNAME, luaopen_base, 1);
	lua_pop(L, 1);
	luaL_requiref(L, LUA_COLIBNAME, luaopen_coroutine, 1);
	lua_pop(L, 1);
	luaL_requiref(L, LUA_TABLIBNAME, luaopen_table, 1);
	lua_pop(L, 1);
	luaL_requiref(L, LUA_STRLIBNAME, luaopen_string, 1);
	lua_pop(L, 1);
	luaL_requiref(L, LUA_MATHLIBNAME, luaopen_math, 1);
	lua_pop(L, 1);
	luaL_requiref(L, LUA_UTF8LIBNAME, luaopen_utf8, 1);
	lua_pop(L, 1);
	// the base library's ways out: files and bytecode
	for (const char* name : { "dofile", "loadfile" }) {
		lua_pushnil(L);
		lua_setglobal(L, name);
	}
	lua_getglobal(L, "string");
	lua_pushnil(L);
	lua_setfield(L, -2, "dump");
	lua_pop(L, 1);
	lua_pushcfunction(L, &Api::load);
	lua_setglobal(L, "load");
	lua_pushcfunction(L, &Api::setmetatable);
	lua_setglobal(L, "setmetatable");
	lua_getglobal(L, LUA_COLIBNAME);
	const luaL_Reg coroutines[] = { { "resume", &Api::co_resume }, { "wrap", &Api::co_wrap }, { "close", &Api::co_close }, { nullptr, nullptr } };
	luaL_setfuncs(L, coroutines, 0);
	lua_pop(L, 1);
	lua_pushcfunction(L, &Api::collectgarbage);
	lua_setglobal(L, "collectgarbage");
	lua_pushcfunction(L, &Api::require);
	lua_setglobal(L, "require");
	lua_pushliteral(L, "info");
	lua_pushcclosure(L, &Api::log, 1);
	lua_setglobal(L, "print");
	lua_newtable(L);
	lua_setfield(L, LUA_REGISTRYINDEX, "odin.loaded");
}

void LuaPlugin::install_api() {
	lua_State* L = L_;
	lua_newtable(L); // odin
	const int odin = lua_gettop(L);
	// odin.<table>[.<sub>] created on demand
	auto table = [&](std::string_view path) {
		lua_pushvalue(L, odin);
		size_t at = 0;
		while (at <= path.size()) {
			const size_t dot = std::min(path.find('.', at), path.size());
			const std::string part(path.substr(at, dot - at));
			at = dot + 1;
			if (lua_getfield(L, -1, part.c_str()) != LUA_TTABLE) {
				lua_pop(L, 1);
				lua_newtable(L);
				lua_pushvalue(L, -1);
				lua_setfield(L, -3, part.c_str());
			}
			lua_remove(L, -2);
		}
	}; // leaves the table on the stack
	for (const Binding& b : kBindings) {
		table(b.table);
		lua_pushlightuserdata(L, const_cast<Binding*>(&b));
		lua_pushcclosure(L, &Api::call, 1);
		lua_setfield(L, -2, b.name);
		lua_pop(L, 1);
	}
	auto set = [&](std::string_view path, const char* name, lua_CFunction fn) {
		table(path);
		lua_pushcfunction(L, fn);
		lua_setfield(L, -2, name);
		lua_pop(L, 1);
	};
	set("commands", "register", &Api::register_command);
	set("ai.tools", "register", &Api::register_tool);
	set("events", "on", &Api::on);
	set("events", "off", &Api::off);
	set("timer", "after", &Api::after);
	set("timer", "every", &Api::every);
	set("timer", "cancel", &Api::cancel);
	table("log");
	for (const char* level : { "debug", "info", "warn", "error" }) {
		lua_pushstring(L, level);
		lua_pushcclosure(L, &Api::log, 1);
		lua_setfield(L, -2, level);
	}
	lua_pop(L, 1);
	lua_pushcfunction(L, &Api::sleep);
	lua_setfield(L, odin, "sleep");
	lua_pushcfunction(L, &Api::time);
	lua_setfield(L, odin, "time");
	lua_pushcfunction(L, &Api::date);
	lua_setfield(L, odin, "date");
	// odin.plugin: who it is, where, which API
	lua_newtable(L);
	lua_pushstring(L, id_.c_str());
	lua_setfield(L, -2, "id");
	lua_pushstring(L, path_text(dir_).c_str());
	lua_setfield(L, -2, "dir");
	lua_pushinteger(L, plugins::kHostApiVersion);
	lua_setfield(L, -2, "api");
	push_json(L, settings_.is_object() ? settings_ : Json::object());
	lua_setfield(L, -2, "settings");
	push_json(L, [&] {
		Json g = Json::array();
		for (const std::string& p : granted_) g.push(p);
		return g;
	}());
	lua_setfield(L, -2, "permissions");
	lua_setfield(L, odin, "plugin");
	lua_pushstring(L, kHostVersion);
	lua_setfield(L, odin, "version");
	lua_setglobal(L, "odin");
}

LuaPlugin::Task* LuaPlugin::new_task(std::string what, const Json* reply_id) {
	lua_State* co = lua_newthread(L_);
	const int ref = luaL_ref(L_, LUA_REGISTRYINDEX);
	lua_sethook(co, &LuaPlugin::hook, kHookMask, kHookEvery);
	auto task = std::make_unique<Task>();
	task->co = co;
	task->ref = ref;
	task->what = std::move(what);
	if (reply_id) {
		task->reply_id = *reply_id;
		task->replies = true;
	}
	Task* raw = task.get();
	tasks_[co] = std::move(task);
	return raw;
}

LuaPlugin::Task* LuaPlugin::task_of(lua_State* L) {
	const auto it = tasks_.find(L);
	return it == tasks_.end() ? nullptr : it->second.get();
}

void LuaPlugin::resume(Task* task, int nargs) {
	if (dead_) return;
	slice_start_ = Clock::now();
	slice_instructions_ = 0;
	calls_seen_ = 0;
	ticks_ = 0;
	current_ = task;
	active_ = task->co;
	running_ = this;
	enforce_ = true;
	host_.slice_begin(id_);
	int nres = 0;
	const int status = lua_resume(task->co, nullptr, nargs, &nres);
	host_.slice_end();
	enforce_ = false;
	running_ = nullptr;
	active_ = nullptr;
	current_ = nullptr;
	if (status == LUA_YIELD) {
		lua_pop(task->co, nres);
		if (!task->waiting_call && !task->waiting_timer) {
			finish(task, false, Json(), "coroutine.yield() at the top of a handler (yield inside a coroutine of your own)");
			fail("a handler yielded outside of an odin.* call");
		}
		return;
	}
	if (status == LUA_OK) {
		std::string error;
		Json value = nres > 0 ? lua_to_json(task->co, -nres, error) : Json();
		lua_settop(task->co, 0);
		if (!error.empty()) {
			finish(task, false, Json(), "its result cannot be sent: " + error);
			return;
		}
		finish(task, true, std::move(value), {});
		return;
	}
	std::string message = describe(task->co, -1);
	if (!poison_.empty() && message.find(poison_) == std::string::npos) message = poison_ + " (" + message + ")";
	if (memory_hit_ && poison_.empty()) message = "memory limit exceeded (" + std::to_string(limits_.memory >> 20) + " MB): " + message;
	luaL_traceback(L_, task->co, message.c_str(), 0);
	const std::string trace = describe(L_, -1);
	lua_pop(L_, 1);
	const std::string what = task->what;
	finish(task, false, Json(), message);
	host_.log(id_, "error", what + " failed: " + trace);
	fail(message);
}

void LuaPlugin::finish(Task* task, bool ok, Json value, const std::string& error) {
	if (ok && task->what == "main") {
		// plugin.load's answer: what the plugin registered
		Json commands = Json::array();
		for (const auto& [command, ref] : commands_) commands.push(command);
		Json kinds = Json::array();
		for (const auto& [kind, list] : handlers_)
			if (!list.empty()) kinds.push(kind);
		value = Json::object({ { "id", id_ }, { "commands", std::move(commands) }, { "events", std::move(kinds) } });
	}
	if (task->replies) {
		if (ok) host_.reply(task->reply_id, std::move(value));
		else host_.reply_error(task->reply_id, plugins::kErrFailed, error);
		task->replies = false;
	}
	drop_task(task);
}

void LuaPlugin::drop_task(Task* task) {
	if (task->waiting_call) calls_.erase(task->waiting_call);
	if (task->waiting_timer) timers_.erase(task->waiting_timer);
	if (L_) luaL_unref(L_, LUA_REGISTRYINDEX, task->ref);
	tasks_.erase(task->co);
}

void LuaPlugin::fail(const std::string& reason) {
	if (dead_) return;
	dead_ = true;
	failure_ = reason;
	// what still waits gets an answer: the plugin is gone
	for (auto& [co, task] : tasks_) {
		if (task->replies) host_.reply_error(task->reply_id, plugins::kErrFailed, "the plugin stopped: " + reason);
		task->replies = false;
	}
	calls_.clear();
	host_.plugin_failed(*this, reason);
}

void LuaPlugin::start_function(int fn_ref, std::string what, const Json* reply_id, const Json* arg) {
	if (dead_) {
		if (reply_id) host_.reply_error(*reply_id, plugins::kErrFailed, "the plugin stopped: " + failure_);
		return;
	}
	Task* task = new_task(std::move(what), reply_id);
	lua_rawgeti(task->co, LUA_REGISTRYINDEX, fn_ref);
	int nargs = 0;
	if (arg) {
		push_json(task->co, *arg);
		nargs = 1;
	}
	resume(task, nargs);
}

void LuaPlugin::start(const Json& reply_id) {
	std::string error;
	if (!create_state(error)) {
		host_.reply_error(reply_id, plugins::kErrFailed, error);
		fail(error);
		return;
	}
	const fs::path file = dir_ / u8path(main_.empty() ? std::string("main.lua") : main_);
	const fs::path real = solid(file);
	std::string text;
	if (!within(real, solid(dir_)) || !read_file(real, text)) {
		error = "cannot read " + path_text(file);
		host_.reply_error(reply_id, plugins::kErrFailed, error);
		fail(error);
		return;
	}
	const std::string chunk = "@" + (main_.empty() ? std::string("main.lua") : main_);
	Task* task = new_task("main", nullptr);
	host_.slice_begin(id_);
	const int loaded = luaL_loadbufferx(task->co, text.data(), text.size(), chunk.c_str(), "t");
	host_.slice_end();
	if (loaded != LUA_OK) {
		error = describe(task->co, -1);
		drop_task(task);
		host_.reply_error(reply_id, plugins::kErrFailed, error);
		host_.log(id_, "error", "cannot load: " + error);
		fail(error);
		return;
	}
	// the main chunk's task answers plugin.load with what the plugin registered
	task->replies = true;
	task->reply_id = reply_id;
	task->what = "main";
	resume(task, 0);
}

void LuaPlugin::invoke(const Json& reply_id, const std::string& command, const Json& args) {
	const auto it = commands_.find(command);
	if (it == commands_.end()) {
		host_.reply_error(reply_id, plugins::kErrFailed, "no command " + command + " in " + id_);
		return;
	}
	start_function(it->second, "command " + command, &reply_id, &args);
}

void LuaPlugin::call_tool(const Json& reply_id, const std::string& tool, const Json& args) {
	const auto it = tools_.find(tool);
	if (it == tools_.end()) {
		host_.reply_error(reply_id, plugins::kErrFailed, "no tool " + tool + " in " + id_);
		return;
	}
	start_function(it->second, "tool " + tool, &reply_id, &args);
}

void LuaPlugin::event(const std::string& kind, const Json& data) {
	const auto it = handlers_.find(kind);
	if (it == handlers_.end()) return;
	const std::vector<std::pair<long long, int>> list = it->second; // a handler may remove itself
	for (const auto& [handle, ref] : list) {
		if (dead_) return;
		// removed by a handler before it: its reference may hold something else by now
		const auto now = handlers_.find(kind);
		if (now == handlers_.end() || std::none_of(now->second.begin(), now->second.end(), [&](const auto& h) { return h.first == handle; })) continue;
		start_function(ref, "event " + kind, nullptr, &data);
	}
}

void LuaPlugin::deliver(long long call_id, bool ok, const Json& value) {
	const auto it = calls_.find(call_id);
	if (it == calls_.end() || dead_) return;
	Task* task = it->second;
	calls_.erase(it);
	task->waiting_call = 0;
	lua_pushboolean(task->co, ok);
	if (ok) push_json(task->co, value);
	else {
		const std::string message = value.is_string() ? value.as_string() : value.dump();
		lua_pushlstring(task->co, message.data(), message.size());
	}
	resume(task, 2);
}

long long LuaPlugin::add_timer(int interval_ms, int fn, Task* sleeper, bool repeat) {
	Timer t;
	t.id = next_timer_++;
	t.due = Clock::now() + std::chrono::milliseconds(interval_ms);
	t.interval_ms = repeat ? interval_ms : 0;
	t.fn = fn;
	t.sleeper = sleeper;
	timers_[t.id] = t;
	return t.id;
}

Clock::time_point LuaPlugin::next_due() const {
	Clock::time_point due = Clock::time_point::max();
	if (dead_) return due;
	for (const auto& [id, t] : timers_) due = std::min(due, t.due);
	return due;
}

void LuaPlugin::run_due(Clock::time_point now) {
	std::vector<long long> due;
	for (const auto& [id, t] : timers_)
		if (t.due <= now) due.push_back(id);
	for (const long long id : due) {
		if (dead_) return;
		auto it = timers_.find(id);
		if (it == timers_.end()) continue;
		if (Task* sleeper = it->second.sleeper) {
			timers_.erase(it);
			sleeper->waiting_timer = 0;
			resume(sleeper, 0);
			continue;
		}
		const int fn = it->second.fn;
		if (it->second.interval_ms > 0) {
			it->second.due = now + std::chrono::milliseconds(it->second.interval_ms);
		} else {
			timers_.erase(it);
		}
		const bool once = !timers_.count(id);
		start_function(fn, "timer", nullptr, nullptr);
		// a one-shot timer's function is released once its task holds it
		if (once && L_) luaL_unref(L_, LUA_REGISTRYINDEX, fn);
	}
}

std::vector<std::string> LuaPlugin::commands() const {
	std::vector<std::string> out;
	for (const auto& [id, ref] : commands_) out.push_back(id);
	return out;
}

size_t LuaPlugin::handlers(const std::string& kind) const {
	const auto it = handlers_.find(kind);
	return it == handlers_.end() ? 0 : it->second.size();
}

} // namespace ed::plugin_host

void odin_lua_tick(size_t work) {
	ed::plugin_host::LuaPlugin* p = ed::plugin_host::LuaPlugin::running_;
	if (!p || !p->active_) return;
	p->ticks_ += work;
	if (p->ticks_ < 16 && p->poison_.empty()) return;
	p->ticks_ = 0;
	p->check_budget(p->active_);
}
