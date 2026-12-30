#include "plugins/host_protocol.hpp"

#include <algorithm>
#include <cctype>

namespace ed::plugins {

Json rpc_request(long long id, std::string_view method, Json params) {
	return Json::object({ { "jsonrpc", "2.0" }, { "id", id }, { "method", method }, { "params", std::move(params) } });
}

Json rpc_notification(std::string_view method, Json params) {
	return Json::object({ { "jsonrpc", "2.0" }, { "method", method }, { "params", std::move(params) } });
}

Json rpc_result(const Json& id, Json result) {
	return Json::object({ { "jsonrpc", "2.0" }, { "id", id }, { "result", std::move(result) } });
}

Json rpc_error(const Json& id, int code, std::string_view message) {
	return Json::object({ { "jsonrpc", "2.0" }, { "id", id }, { "error", Json::object({ { "code", code }, { "message", message } }) } });
}

const std::vector<MethodInfo>& host_methods() {
	static const std::vector<MethodInfo> methods = {
		{ "commands.register", Need::None, false },
		{ "commands.execute", Need::Commands, true },
		{ "workspace.folders", Need::None, true },
		{ "workspace.read", Need::Fs, true },
		{ "workspace.write", Need::FsWrite, true },
		{ "workspace.watch", Need::Fs, true },
		{ "workspace.find", Need::Fs, true },
		{ "workspace.search", Need::Fs, true },
		{ "editor.active", Need::None, true },
		{ "editor.selections", Need::None, true },
		{ "editor.edit", Need::FsWrite, true },
		{ "editor.decorate", Need::None, true },
		{ "editor.diagnostics", Need::None, true },
		{ "ui.status.set", Need::None, false },
		{ "ui.status.clear", Need::None, false },
		{ "ui.title.set", Need::None, false },
		{ "ui.title.clear", Need::None, false },
		{ "ui.sidebar.set", Need::None, false },
		{ "ui.sidebar.clear", Need::None, false },
		{ "ui.modal.open", Need::None, true },
		{ "ui.modal.close", Need::None, false },
		{ "ui.quickpick", Need::None, true },
		{ "ui.input", Need::None, true },
		{ "ui.toast", Need::None, false },
		{ "ui.inbox.add", Need::None, false },
		{ "config.get", Need::None, true },
		{ "config.set", Need::None, true },
		{ "secrets.get", Need::Secrets, true },
		{ "secrets.set", Need::Secrets, true },
		{ "secrets.delete", Need::Secrets, true },
		{ "process.spawn", Need::Process, true },
		{ "process.kill", Need::Process, true },
		{ "http.request", Need::Network, true },
		{ "ai.tools.register", Need::AiSessions, true },
		{ "ai.tools.unregister", Need::AiSessions, true },
		{ "ai.send", Need::AiSessions, true },
		{ "ai.activity", Need::AiSessions, true },
		{ "ai.delegate", Need::AiSessions, true },
		{ "log.write", Need::None, false },
	};
	return methods;
}

const MethodInfo* find_method(std::string_view method) {
	for (const MethodInfo& m : host_methods())
		if (m.method == method) return &m;
	return nullptr;
}

namespace {

bool host_chars(std::string_view s) {
	if (s.empty()) return false;
	return std::all_of(s.begin(), s.end(), [](char c) {
		return std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '*' || c == ':';
	});
}

std::string lower(std::string_view s) {
	std::string out(s);
	for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	return out;
}

// `inner` is `outer` or below it (both absolute, normal)
bool within(const fs::path& inner, const fs::path& outer) {
	if (outer.empty()) return false;
	auto i = inner.begin();
	for (auto o = outer.begin(); o != outer.end(); ++o, ++i) {
		if (o->empty() && std::next(o) == outer.end()) break; // a trailing separator
		if (i == inner.end()) return false;
#ifdef _WIN32
		if (lower(i->string()) != lower(o->string())) return false;
#else
		if (*i != *o) return false;
#endif
	}
	return true;
}

fs::path u8(std::string_view s) {
	return fs::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

// a path as normal as the file system lets us make it (symbolic links of folders that exist resolved)
fs::path solid(const fs::path& p) {
	std::error_code ec;
	fs::path out = fs::weakly_canonical(p, ec);
	if (ec) out = p.lexically_normal();
	return out;
}

} // namespace

bool valid_permission(std::string_view p) {
	if (p == "fs:workspace" || p == "fs:any" || p == "process:spawn" || p == "ai:sessions" || p == "commands" || p == "secrets" || p == "native") return true;
	if (p.starts_with("network:")) return host_chars(p.substr(8));
	return false;
}

bool has(const std::vector<std::string>& granted, std::string_view permission) {
	return std::find(granted.begin(), granted.end(), permission) != granted.end();
}

std::optional<fs::path> resolve_path(std::string_view path, const PathScope& scope) {
	if (path.empty()) return std::nullopt;
	fs::path p = u8(path);
	if (p.is_relative()) {
		if (scope.roots.empty()) return std::nullopt;
		p = scope.roots.front() / p;
	}
	return p.lexically_normal();
}

std::string check_path(std::string_view path, const PathScope& scope, const std::vector<std::string>& granted, bool write) {
	const auto p = resolve_path(path, scope);
	if (!p) return scope.roots.empty() && !path.empty() ? "no workspace folder is open" : "no path given";
	if (has(granted, "fs:any")) return {};
	const fs::path real = solid(*p);
	if (!write && !scope.plugin_dir.empty() && within(real, solid(scope.plugin_dir))) return {}; // its own files
	if (!has(granted, "fs:workspace")) return "permission fs:workspace needed";
	for (const fs::path& root : scope.roots)
		if (within(real, solid(root))) return {};
	return "outside the workspace's folders (fs:any needed)";
}

std::string url_host(std::string_view url) {
	const std::string u = lower(url);
	size_t start = 0;
	if (u.starts_with("https://")) start = 8;
	else if (u.starts_with("http://")) start = 7;
	else return {};
	size_t end = u.find_first_of("/?#", start);
	std::string authority = u.substr(start, end == std::string::npos ? std::string::npos : end - start);
	if (const size_t at = authority.rfind('@'); at != std::string::npos) authority = authority.substr(at + 1);
	if (const size_t colon = authority.rfind(':'); colon != std::string::npos && authority.find(']') == std::string::npos)
		authority = authority.substr(0, colon);
	// a plain host name or address only: what curl would read otherwise ("{a,b}", spaces, escapes) is refused
	if (!std::all_of(authority.begin(), authority.end(), [](char c) {
			return std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '_' || c == ':' || c == '[' || c == ']';
		}))
		return {};
	return authority;
}

std::string check_url(std::string_view url, const std::vector<std::string>& granted) {
	const std::string host = url_host(url);
	if (host.empty()) return "not an http(s) URL";
	for (const std::string& g : granted) {
		if (!g.starts_with("network:")) continue;
		const std::string want = lower(std::string_view(g).substr(8));
		if (want == "*" || want == host) return {};
		if (want.starts_with("*.") && host.size() > want.size() - 1 && host.ends_with(want.substr(1))) return {};
	}
	return "permission network:" + host + " needed";
}

std::string check_request(std::string_view method, const Json& params, const std::vector<std::string>& granted, const PathScope* scope) {
	const MethodInfo* m = find_method(method);
	if (!m) return "unknown method " + std::string(method);
	switch (m->need) {
	case Need::None: return {};
	case Need::Fs:
	case Need::FsWrite: {
		const std::string& path = params["path"].as_string();
		if (scope && !path.empty()) return check_path(path, *scope, granted, m->need == Need::FsWrite);
		if (has(granted, "fs:workspace") || has(granted, "fs:any")) return {};
		return "permission fs:workspace needed";
	}
	case Need::Process: return has(granted, "process:spawn") ? std::string() : std::string("permission process:spawn needed");
	case Need::Network: return check_url(params["url"].as_string(), granted);
	case Need::Secrets: return has(granted, "secrets") ? std::string() : std::string("permission secrets needed");
	case Need::AiSessions: return has(granted, "ai:sessions") ? std::string() : std::string("permission ai:sessions needed");
	case Need::Commands: {
		const std::string& command = params["command"].as_string();
		if (command_owned_by(command, params["plugin"].as_string()) || has(granted, "commands")) return {};
		return "permission commands needed (" + command + " is not a command of the plugin)";
	}
	case Need::Unknown: break;
	}
	return "unknown method " + std::string(method);
}

Grant read_grant(std::string_view state_json, std::string_view id) {
	Grant g;
	const auto doc = Json::parse(state_json);
	if (!doc || !doc->is_object() || !doc->has(id)) return g;
	const Json& entry = (*doc)[id];
	g.found = true;
	g.enabled = entry["enabled"].as_bool(false);
	g.source = entry["source"].as_string();
	g.version = entry["version"].as_string();
	for (const Json& p : entry["granted"].items())
		if (p.is_string() && valid_permission(p.as_string())) g.granted.push_back(p.as_string());
	return g;
}

bool CrashWindow::crashed(Clock::time_point now) {
	times_.push_back(now);
	return recent(now) > restarts_;
}

int CrashWindow::recent(Clock::time_point now) {
	while (!times_.empty() && now - times_.front() > window_) times_.pop_front();
	return static_cast<int>(times_.size());
}

bool valid_plugin_id(std::string_view id) {
	if (id.empty() || id.size() > 128 || id.front() == '.' || id.back() == '.' || id.find('.') == std::string_view::npos) return false;
	return std::all_of(id.begin(), id.end(), [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.'; });
}

bool command_owned_by(std::string_view command, std::string_view plugin_id) {
	if (command.size() <= plugin_id.size() + 1 || !command.starts_with(plugin_id) || command[plugin_id.size()] != '.') return false;
	return std::all_of(command.begin(), command.end(), [](char c) {
		return std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '_';
	});
}

} // namespace ed::plugins
