#include "plugin_host/host.hpp"

#include "plugins/host_protocol.hpp"

#include <algorithm>

namespace ed::plugin_host {

using plugins::rpc_error;
using plugins::rpc_notification;
using plugins::rpc_request;
using plugins::rpc_result;

namespace {

fs::path u8path(std::string_view s) {
	return fs::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

} // namespace

Host::Host(Send send) : send_(std::move(send)) {}

Host::~Host() {
	plugins_.clear();
	closing_.clear();
}

void Host::write(const Json& message) {
	if (send_) send_(message.dump());
}

void Host::announce() {
	write(rpc_notification("host.ready", Json::object({ { "version", kHostVersion }, { "api", plugins::kHostApiVersion }, { "runtime", "Lua 5.4" } })));
}

void Host::handle_line(std::string_view line) {
	while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.remove_suffix(1);
	if (line.empty()) return;
	const auto message = Json::parse(line);
	if (!message || !message->is_object()) {
		write(rpc_error(Json(), -32700, "not a JSON-RPC message"));
		return;
	}
	handle(*message);
}

void Host::handle(const Json& message) {
	const std::string& method = message["method"].as_string();
	if (method.empty()) {
		if (message.has("id") && (message.has("result") || message.has("error"))) handle_response(message);
		return;
	}
	if (message.has("id") && !message["id"].is_null()) handle_request(message["id"], method, message["params"]);
	else handle_notification(method, message["params"]);
}

void Host::handle_request(const Json& id, const std::string& method, const Json& params) {
	if (method == "plugin.load") {
		const std::string plugin = params["id"].as_string();
		if (!plugins::valid_plugin_id(plugin)) {
			reply_error(id, plugins::kErrBadParams, "not a plugin id: " + plugin);
			return;
		}
		if (params["dir"].as_string().empty()) {
			reply_error(id, plugins::kErrBadParams, "plugin.load needs its folder (dir)");
			return;
		}
		// loaded again (hot reload): the old one goes first
		if (auto it = plugins_.find(plugin); it != plugins_.end()) {
			closing_.push_back(std::move(it->second));
			plugins_.erase(it);
		}
		std::vector<std::string> granted;
		for (const Json& p : params["granted"].items())
			if (p.is_string() && plugins::valid_permission(p.as_string())) granted.push_back(p.as_string());
		Limits limits = defaults_;
		const Json& l = params["limits"];
		// the editor may only make them stricter
		if (l["time_ms"].is_number() && l["time_ms"].as_int() > 0) limits.time_ms = std::min(limits.time_ms, l["time_ms"].as_int());
		if (l["instructions"].is_number() && l["instructions"].as_number() > 0)
			limits.instructions = limits.instructions > 0 ? std::min<long long>(limits.instructions, static_cast<long long>(l["instructions"].as_number()))
				: static_cast<long long>(l["instructions"].as_number());
		if (l["memory_mb"].is_number() && l["memory_mb"].as_int() > 0)
			limits.memory = std::min(limits.memory, static_cast<size_t>(l["memory_mb"].as_int()) << 20);
		auto p = std::make_unique<LuaPlugin>(*this, plugin, u8path(params["dir"].as_string()), params["main"].as_string_or("main.lua"), std::move(granted),
			params["settings"], limits);
		LuaPlugin* raw = p.get();
		plugins_[plugin] = std::move(p);
		raw->start(id);
		return;
	}
	if (method == "plugin.unload") {
		const std::string plugin = params["id"].as_string();
		auto it = plugins_.find(plugin);
		const bool was = it != plugins_.end();
		if (was) {
			closing_.push_back(std::move(it->second));
			plugins_.erase(it);
		}
		reply(id, Json::object({ { "unloaded", was } }));
		return;
	}
	if (method == "command.invoke" || method == "ai.tool.call") {
		LuaPlugin* p = find(params["id"].as_string());
		if (!p || p->dead()) {
			reply_error(id, plugins::kErrFailed, "plugin " + params["id"].as_string() + " is not loaded");
			return;
		}
		if (method == "command.invoke") p->invoke(id, params["command"].as_string(), params["args"]);
		else p->call_tool(id, params["tool"].as_string(), params["args"]);
		return;
	}
	if (method == "host.ping") {
		Json loaded = Json::array();
		for (const auto& [pid, p] : plugins_) loaded.push(pid);
		reply(id, Json::object({ { "plugins", std::move(loaded) } }));
		return;
	}
	if (method == "host.shutdown") {
		reply(id, Json::object());
		quit_ = true;
		return;
	}
	reply_error(id, plugins::kErrUnknownMethod, "unknown method " + method);
}

void Host::handle_notification(const std::string& method, const Json& params) {
	if (method == "event") {
		const std::string kind = params["kind"].as_string();
		if (kind.empty()) return;
		const std::string only = params["id"].as_string();
		std::vector<LuaPlugin*> targets;
		for (auto& [pid, p] : plugins_)
			if ((only.empty() || pid == only) && !p->dead()) targets.push_back(p.get());
		for (LuaPlugin* p : targets) p->event(kind, params["data"]);
		return;
	}
	if (method == "host.shutdown") quit_ = true;
}

void Host::handle_response(const Json& message) {
	const long long id = static_cast<long long>(message["id"].as_number(-1));
	const auto it = calls_.find(id);
	if (it == calls_.end()) return;
	const std::string plugin = it->second;
	calls_.erase(it);
	LuaPlugin* p = find(plugin);
	if (!p) return;
	if (message.has("error")) {
		const Json& e = message["error"];
		p->deliver(id, false, Json(e.is_object() ? e["message"].as_string_or("the editor refused") : e.as_string_or("the editor refused")));
	} else {
		p->deliver(id, true, message["result"]);
	}
}

Clock::time_point Host::next_deadline() const {
	Clock::time_point due = Clock::time_point::max();
	for (const auto& [id, p] : plugins_) due = std::min(due, p->next_due());
	return due;
}

void Host::run_timers(Clock::time_point now) {
	std::vector<LuaPlugin*> due;
	for (auto& [id, p] : plugins_)
		if (p->next_due() <= now) due.push_back(p.get());
	for (LuaPlugin* p : due) p->run_due(now);
}

void Host::sweep() {
	for (auto it = plugins_.begin(); it != plugins_.end();) {
		if (it->second->dead()) {
			closing_.push_back(std::move(it->second));
			it = plugins_.erase(it);
		} else {
			++it;
		}
	}
	if (closing_.empty()) return;
	// their calls still out are forgotten: an answer that comes later finds no plugin
	for (auto it = calls_.begin(); it != calls_.end();) {
		if (!plugins_.count(it->second)) it = calls_.erase(it);
		else ++it;
	}
	closing_.clear();
}

long long Host::request(const LuaPlugin& from, std::string_view method, Json params) {
	const long long id = next_id_++;
	params.set("plugin", from.id());
	calls_[id] = from.id();
	write(rpc_request(id, method, std::move(params)));
	return id;
}

void Host::notify(std::string_view method, Json params) { write(rpc_notification(method, std::move(params))); }

void Host::reply(const Json& id, Json result) { write(rpc_result(id, std::move(result))); }

void Host::reply_error(const Json& id, int code, std::string_view message) { write(rpc_error(id, code, message)); }

void Host::plugin_failed(const LuaPlugin& plugin, const std::string& reason) {
	write(rpc_notification("plugin.failed", Json::object({ { "plugin", plugin.id() }, { "reason", reason } })));
}

void Host::log(const std::string& plugin, std::string_view level, std::string_view message) {
	write(rpc_notification("log.write", Json::object({ { "plugin", plugin }, { "level", level }, { "message", message } })));
}

void Host::slice_begin(const std::string& plugin) {
	{
		std::lock_guard<std::mutex> lock(slice_mutex_);
		slice_plugin_ = plugin;
	}
	slice_.store(++slices_);
}

void Host::slice_end() { slice_.store(0); }

std::string Host::slice_plugin() const {
	std::lock_guard<std::mutex> lock(slice_mutex_);
	return slice_plugin_;
}

LuaPlugin* Host::find(const std::string& id) {
	const auto it = plugins_.find(id);
	return it == plugins_.end() ? nullptr : it->second.get();
}

} // namespace ed::plugin_host
