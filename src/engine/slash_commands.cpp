#include "engine/slash_commands.hpp"

#include "core/fuzzy.hpp"

#include <algorithm>
#include <cctype>

namespace ed::engine::slash {

namespace {

bool name_char(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == ':' || c == '.'; }

std::string lower(std::string_view s) {
	std::string out(s);
	for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	return out;
}

std::string trim(std::string_view s) {
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
	return std::string(s);
}

Command ui(std::string name, std::string target, std::string description, std::string hint = {}, std::vector<std::string> aliases = {}) {
	Command c;
	c.name = std::move(name);
	c.kind = Command::Kind::UiAction;
	c.ui = std::move(target);
	c.description = std::move(description);
	c.args_hint = std::move(hint);
	c.source = "editor";
	c.aliases = std::move(aliases);
	return c;
}

const Command* find(const std::vector<Command>& list, std::string_view name) {
	for (const Command& c : list) {
		if (c.name == name) return &c;
	}
	for (const Command& c : list) {
		if (std::find(c.aliases.begin(), c.aliases.end(), name) != c.aliases.end()) return &c;
	}
	return nullptr;
}

} // namespace

Invocation parse(std::string_view text) {
	Invocation out;
	const std::string t = trim(text);
	if (t.size() < 2 || t[0] != '/') return out;
	size_t end = 1;
	while (end < t.size() && name_char(t[end])) ++end;
	// "/usr/bin/x", "/ hello", "/é": not a command
	if (end == 1 || (end < t.size() && !std::isspace(static_cast<unsigned char>(t[end])))) return out;
	out.ok = true;
	out.name = t.substr(1, end - 1);
	out.args = trim(std::string_view(t).substr(end));
	return out;
}

std::vector<Command> from_claude(const Json& commands) {
	std::vector<Command> out;
	for (const Json& j : commands.items()) {
		Command c;
		c.name = j["name"].as_string();
		if (c.name.empty()) continue;
		c.description = j["description"].as_string();
		c.args_hint = j["argumentHint"].as_string();
		c.source = j["builtin"].as_bool() ? "builtin" : !j["plugin"].as_string().empty() ? "plugin" : "custom";
		for (const Json& a : j["aliases"].items()) {
			if (a.is_string()) c.aliases.push_back(a.as_string());
		}
		out.push_back(std::move(c));
	}
	return out;
}

std::vector<Command> from_names(const Json& names, const Json& terminal) {
	std::vector<Command> out;
	for (const Json& n : names.items()) {
		if (!n.is_string() || n.as_string().empty()) continue;
		Command c;
		c.name = n.as_string();
		c.source = "builtin";
		for (const Json& t : terminal.items()) {
			if (t.is_string() && t.as_string() == c.name) c.kind = Command::Kind::Unsupported;
		}
		out.push_back(std::move(c));
	}
	return out;
}

std::vector<Command> from_acp(const Json& available) {
	std::vector<Command> out;
	for (const Json& j : available.items()) {
		Command c;
		c.name = j["name"].as_string();
		if (!c.name.empty() && c.name.front() == '/') c.name.erase(0, 1);
		if (c.name.empty()) continue;
		c.description = j["description"].as_string();
		c.args_hint = j["input"]["hint"].as_string();
		c.source = "builtin";
		out.push_back(std::move(c));
	}
	return out;
}

std::vector<Command> editor_common(bool login) {
	std::vector<Command> out = {
		ui("clear", "clear", "Start a new session in the same folder (this one stays in the history)", "", { "new" }),
		ui("model", "model", "Choose the model (with a name: switch to it)", "[model]"),
		ui("resume", "resume", "Switch to another session", "", { "continue" }),
	};
	if (login) out.push_back(ui("login", "login", "Sign in to the engine"));
	return out;
}

std::vector<Command> claude_builtin() {
	std::vector<Command> out = editor_common(true);
	out.push_back(ui("mcp", "connectors", "MCP servers: status, sign in, reconnect, enable / disable", "[reconnect|enable|disable <server>]"));
	out.push_back(ui("permissions", "permissions", "Approval rules (what runs without asking)", "", { "allowed-tools" }));
	out.push_back(ui("agents", "team", "The team: bots and their agents"));
	out.push_back(ui("plugin", "plugins", "Plugins, packs and templates", "", { "plugins" }));
	out.push_back(ui("config", "settings", "Settings › AI (with key=value: Claude Code's own setting)", "[key=value]", { "settings" }));
	out.push_back(ui("status", "status", "The session: model, context, cost, MCP servers"));
	out.push_back(ui("cost", "status", "The session's cost and usage"));
	out.push_back(ui("usage", "status", "The session's cost and usage"));
	out.push_back(ui("context", "status", "How full the context is"));
	Command compact;
	compact.name = "compact";
	compact.description = "Free up context by summarizing the conversation so far";
	compact.args_hint = "<optional summarization instructions>";
	compact.source = "builtin";
	out.push_back(std::move(compact));
	return out;
}

std::vector<std::string> login_argv(std::string_view hint) {
	std::string_view h = hint;
	if (const size_t two = h.find("  "); two != std::string_view::npos) h = h.substr(0, two);
	if (const size_t paren = h.find('('); paren != std::string_view::npos) h = h.substr(0, paren);
	std::vector<std::string> out;
	std::string word;
	for (char c : h) {
		if (std::isspace(static_cast<unsigned char>(c))) {
			if (!word.empty()) out.push_back(std::move(word));
			word.clear();
		} else word += c;
	}
	if (!word.empty()) out.push_back(std::move(word));
	return out;
}

std::vector<Command> merge(const std::vector<Command>& engine_list, const std::vector<Command>& known) {
	std::vector<Command> out;
	out.reserve(engine_list.size() + known.size());
	for (const Command& e : engine_list) {
		if (e.name.empty() || e.name.front() == '_') continue;
		if (find(out, e.name)) continue; // listed twice
		Command c = e;
		if (const Command* k = find(known, e.name)) {
			// an alias of the editor's command typed as the engine's own name: the editor's target
			c.kind = k->kind;
			c.ui = k->ui;
			if (c.description.empty() || c.description.starts_with("(removed)")) c.description = k->description;
			if (c.args_hint.empty()) c.args_hint = k->args_hint;
			if (k->kind == Command::Kind::UiAction) c.source = c.source.empty() ? "editor" : c.source;
		}
		out.push_back(std::move(c));
	}
	for (const Command& k : known) {
		if (!find(out, k.name)) out.push_back(k);
	}
	return out;
}

Route route(std::string_view text, const std::vector<Command>& commands) {
	Route r;
	const Invocation inv = parse(text);
	if (!inv.ok) return r;
	r.name = inv.name;
	r.args = inv.args;
	const Command* c = find(commands, inv.name);
	if (!c) return r; // unknown: the engine decides
	if (c->kind == Command::Kind::UiAction) {
		r.action = Route::Action::Ui;
		r.ui = c->ui;
	} else if (c->kind == Command::Kind::Unsupported) {
		r.action = Route::Action::Terminal;
	}
	return r;
}

std::vector<const Command*> filter(const std::vector<Command>& commands, std::string_view query, size_t max) {
	const std::string q = lower(query);
	// the name or an alias fuzzy (core/fuzzy: fzf's score; a prefix scores the most), best first; then
	// the commands whose description has the query (3 characters at least)
	const fuzzy::Pattern pattern(query);
	struct Hit {
		const Command* c;
		int rank;
		int score;
	};
	std::vector<Hit> hits;
	for (const Command& c : commands) {
		int rank = -1, score = 0;
		if (q.empty()) {
			rank = c.kind == Command::Kind::UiAction ? 1 : 2;
		} else {
			std::optional<int> best = pattern.score(c.name);
			for (const std::string& a : c.aliases) {
				if (const std::optional<int> s = pattern.score(a); s && (!best || *s > *best)) best = s;
			}
			if (best) {
				rank = 0;
				score = *best;
			} else if (q.size() >= 3 && lower(c.description).find(q) != std::string::npos) {
				rank = 3;
			}
		}
		if (rank >= 0) hits.push_back({ &c, rank, score });
	}
	std::stable_sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) {
		if (a.rank != b.rank) return a.rank < b.rank;
		if (a.score != b.score) return a.score > b.score;
		return a.c->name < b.c->name;
	});
	std::vector<const Command*> out;
	for (const Hit& h : hits) {
		if (out.size() >= max) break;
		out.push_back(h.c);
	}
	return out;
}

std::string row_text(const Command& c, size_t width) {
	std::string head = "/" + c.name;
	if (!c.args_hint.empty() && c.args_hint.size() <= 32) head += " " + c.args_hint;
	std::string tail = c.description;
	if (const size_t nl = tail.find('\n'); nl != std::string::npos) tail.resize(nl);
	if (c.kind == Command::Kind::Unsupported) tail = "(in a terminal) " + tail;
	std::string out = head;
	if (!tail.empty()) out += "   \xE2\x80\x94  " + tail; // a proportional font: no columns to align
	if (out.size() > width) {
		size_t cut = width - 1;
		while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xC0) == 0x80) --cut; // not inside a UTF-8 sign
		out = out.substr(0, cut) + "\xE2\x80\xA6";
	}
	return out;
}

// ---- MCP ----

std::string tool_prefix(std::string_view server) {
	std::string out;
	for (char c : server) out += (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-') ? c : '_';
	return out;
}

std::string display_name(std::string_view server) {
	const size_t colon = server.rfind(':');
	return std::string(colon == std::string_view::npos ? server : server.substr(colon + 1));
}

std::string status_label(std::string_view status) {
	if (status == "needs-auth") return "needs sign-in";
	if (status == "pending") return "connecting";
	if (status.empty()) return "not reported";
	return std::string(status);
}

std::vector<McpServerState> mcp_from_status(const Json& response) {
	std::vector<McpServerState> out;
	const Json& list = response["mcpServers"];
	for (const Json& j : list.items()) {
		McpServerState s;
		s.name = j["name"].as_string();
		if (s.name.empty()) continue;
		s.status = j["status"].as_string();
		s.error = j["error"].as_string();
		s.error_code = j["error_code"].as_string();
		s.transport = j["transport"].as_string();
		if (s.transport.empty()) s.transport = j["config"]["type"].as_string();
		s.scope = j["scope"].as_string();
		s.source = j["source"].as_string();
		s.version = j["serverInfo"]["version"].as_string();
		for (const Json& t : j["tools"].items()) {
			if (const std::string& n = t["name"].as_string(); !n.empty()) s.tools.push_back(n);
		}
		if (j["toolCount"].is_number()) s.tool_count = j["toolCount"].as_int(-1);
		out.push_back(std::move(s));
	}
	return out;
}

std::vector<McpServerState> mcp_from_init(const Json& line) {
	std::vector<McpServerState> out;
	for (const Json& j : line["mcp_servers"].items()) {
		McpServerState s;
		s.name = j["name"].as_string();
		if (s.name.empty()) continue;
		s.status = j["status"].as_string();
		s.source = j["source"].as_string();
		out.push_back(std::move(s));
	}
	for (const Json& tool : line["tools"].items()) {
		if (!tool.is_string()) continue;
		const std::string& t = tool.as_string();
		if (!t.starts_with("mcp__")) continue;
		const size_t end = t.find("__", 5);
		if (end == std::string::npos) continue;
		const std::string prefix = t.substr(5, end - 5);
		for (McpServerState& s : out) {
			if (tool_prefix(s.name) == prefix) {
				s.tools.push_back(t.substr(end + 2));
				break;
			}
		}
	}
	return out;
}

McpArgs mcp_args(std::string_view args) {
	McpArgs out;
	const std::string a = trim(args);
	const size_t space = a.find(' ');
	out.verb = lower(a.substr(0, space));
	if (space != std::string::npos) out.server = trim(std::string_view(a).substr(space + 1));
	return out;
}

} // namespace ed::engine::slash
