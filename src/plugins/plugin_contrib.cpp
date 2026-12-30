#include "plugins/plugin_contrib.hpp"

#include "core/files.hpp"

#include <algorithm>
#include <atomic>
#include <mutex>

namespace ed::plugins {

namespace {

std::mutex g_mutex;
std::vector<Live> g_live;
std::atomic<uint64_t> g_generation{ 0 };

std::string replace_plugin(std::string text, const fs::path& dir) {
	const std::string folder = files::generic(dir);
	for (size_t at = text.find("${plugin}"); at != std::string::npos; at = text.find("${plugin}", at + folder.size())) text.replace(at, 9, folder);
	return text;
}

} // namespace

void set_live(Live live) {
	{
		std::lock_guard lock(g_mutex);
		auto it = std::find_if(g_live.begin(), g_live.end(), [&](const Live& l) { return l.owner == live.owner; });
		if (it != g_live.end()) *it = std::move(live);
		else g_live.push_back(std::move(live));
	}
	++g_generation;
}

void clear_live(std::string_view owner) {
	{
		std::lock_guard lock(g_mutex);
		g_live.erase(std::remove_if(g_live.begin(), g_live.end(), [&](const Live& l) { return l.owner == owner; }), g_live.end());
	}
	++g_generation;
}

void clear_all_live() {
	{
		std::lock_guard lock(g_mutex);
		g_live.clear();
	}
	++g_generation;
}

std::vector<Live> live() {
	std::lock_guard lock(g_mutex);
	return g_live;
}

uint64_t live_generation() { return g_generation.load(); }

std::string resolve_command(const fs::path& dir, std::string_view command) {
	std::string c = replace_plugin(std::string(command), dir);
	if (c.find('/') != std::string::npos && safe_relative(c)) return files::generic(dir / fs::path(c));
	return c;
}

std::vector<std::string> resolve_args(const fs::path& dir, const std::vector<std::string>& args) {
	std::vector<std::string> out;
	out.reserve(args.size());
	for (const std::string& a : args) out.push_back(replace_plugin(a, dir));
	return out;
}

std::string claude_mcp_config(const std::vector<Live>& all) {
	Json servers = Json::object();
	bool any = false;
	for (const Live& l : all) {
		for (const McpServer& s : l.mcp) {
			Json args = Json::array();
			for (const std::string& a : resolve_args(l.dir, s.args)) args.push(Json(a));
			Json server = Json::object({ { "command", resolve_command(l.dir, s.command) }, { "args", std::move(args) } });
			if (!s.env.empty()) {
				Json env = Json::object();
				for (const std::string& e : s.env) {
					const size_t eq = e.find('=');
					env.set(e.substr(0, eq), replace_plugin(eq == std::string::npos ? std::string() : e.substr(eq + 1), l.dir));
				}
				server.set("env", std::move(env));
			}
			servers.set(s.name, std::move(server));
			any = true;
		}
	}
	if (!any) return {};
	return Json::object({ { "mcpServers", std::move(servers) } }).dump();
}

Json acp_mcp_servers(const std::vector<Live>& all) {
	Json out = Json::array();
	for (const Live& l : all) {
		for (const McpServer& s : l.mcp) {
			Json args = Json::array();
			for (const std::string& a : resolve_args(l.dir, s.args)) args.push(Json(a));
			Json env = Json::array();
			for (const std::string& e : s.env) {
				const size_t eq = e.find('=');
				env.push(Json::object({ { "name", e.substr(0, eq) }, { "value", replace_plugin(eq == std::string::npos ? std::string() : e.substr(eq + 1), l.dir) } }));
			}
			out.push(Json::object({ { "name", s.name }, { "command", resolve_command(l.dir, s.command) }, { "args", std::move(args) }, { "env", std::move(env) } }));
		}
	}
	return out;
}

std::string claude_mcp_config() { return claude_mcp_config(live()); }
Json acp_mcp_servers() { return acp_mcp_servers(live()); }

} // namespace ed::plugins
