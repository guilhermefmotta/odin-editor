#include "team/persona.hpp"

#include "core/files.hpp"
#include "core/json.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <set>
#include <system_error>

namespace ed::team {

namespace {

std::string lower(std::string_view s) {
	std::string out(s);
	std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	return out;
}

std::string trim(std::string_view s) {
	const size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
	return a == std::string_view::npos ? std::string() : std::string(s.substr(a, b - a + 1));
}

std::string unquote(std::string s) {
	s = trim(s);
	if (s.size() >= 2 && (s.front() == '"' || s.front() == '\'') && s.back() == s.front()) s = s.substr(1, s.size() - 2);
	return s;
}

std::string first_line(std::string_view s) {
	std::string out = trim(s.substr(0, s.find('\n')));
	if (out.size() > 160) out = out.substr(0, 157) + "...";
	return out;
}

// name / description of a Markdown file with frontmatter ("" when it has none)
void frontmatter(const std::string& text, std::string& name, std::string& description) {
	std::string body = text;
	std::erase(body, '\r');
	if (!body.starts_with("---\n")) return;
	const size_t end = body.find("\n---", 3);
	if (end == std::string::npos) return;
	size_t at = 4;
	while (at < end) {
		const size_t nl = body.find('\n', at);
		const std::string line = body.substr(at, (nl == std::string::npos ? body.size() : nl) - at);
		at = nl == std::string::npos ? end : nl + 1;
		const size_t colon = line.find(':');
		if (colon == std::string::npos || line.starts_with(" ") || line.starts_with("\t")) continue;
		const std::string key = lower(trim(line.substr(0, colon)));
		if (key == "name") name = unquote(line.substr(colon + 1));
		else if (key == "description") description = unquote(line.substr(colon + 1));
	}
}

std::vector<fs::path> entries(const fs::path& dir) {
	std::vector<fs::path> out;
	std::error_code ec;
	if (!fs::is_directory(dir, ec)) return out;
	for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) out.push_back(it->path());
	std::sort(out.begin(), out.end());
	return out;
}

// `<dir>/<name>.md` and `<dir>/<name>/` (agent.md or agent.json inside): Antigravity's, Claude Code's
void scan_markdown(std::vector<NativeAgent>& out, std::string_view engine, const fs::path& dir, const std::string& scope, bool folders) {
	for (const fs::path& p : entries(dir)) {
		std::error_code ec;
		NativeAgent a;
		a.engine = engine;
		a.scope = scope;
		std::string text;
		if (fs::is_regular_file(p, ec) && p.extension() == ".md") {
			if (lower(p.stem().string()) == "readme" || !files::read(p, text)) continue;
			frontmatter(text, a.name, a.description);
			if (a.name.empty()) a.name = p.stem().string();
			a.file = p;
		} else if (folders && fs::is_directory(p, ec)) {
			if (files::read(p / "agent.md", text)) {
				frontmatter(text, a.name, a.description);
				a.file = p / "agent.md";
			} else if (files::read(p / "agent.json", text)) {
				if (const auto j = Json::parse(text)) {
					a.name = (*j)["name"].as_string();
					a.description = (*j)["description"].as_string();
				}
				a.file = p / "agent.json";
			} else {
				continue;
			}
			if (a.name.empty()) a.name = p.filename().string();
		} else {
			continue;
		}
		a.description = first_line(a.description);
		out.push_back(std::move(a));
	}
}

// Kiro: <dir>/<name>.json (its "name", "description") and .md; the ones Odin publishes left out
void scan_kiro(std::vector<NativeAgent>& out, const fs::path& dir, const std::string& scope) {
	for (const fs::path& p : entries(dir)) {
		const std::string stem = p.stem().string();
		if (stem.starts_with("odin-") || stem.starts_with("custom-editor-")) continue;
		std::string text;
		if (!files::read(p, text)) continue;
		NativeAgent a;
		a.engine = "kiro";
		a.scope = scope;
		a.file = p;
		if (p.extension() == ".json") {
			const auto j = Json::parse(text);
			if (!j || !j->is_object()) continue;
			a.name = (*j)["name"].as_string();
			a.description = (*j)["description"].as_string();
		} else if (p.extension() == ".md") {
			frontmatter(text, a.name, a.description);
		} else {
			continue;
		}
		if (a.name.empty()) a.name = stem;
		a.description = first_line(a.description);
		out.push_back(std::move(a));
	}
}

} // namespace

bool has_native_agents(std::string_view engine) { return engine == "claude" || engine == "agy" || engine == "opencode" || engine == "kiro"; }

std::vector<NativeAgent> native_agents(std::string_view engine, const fs::path& home, const std::vector<fs::path>& roots) {
	std::vector<NativeAgent> out;
	if (engine == "agy") {
		// Antigravity: a workspace's .agents/agents (or .agent, _agents, _agent), the machine's ~/.gemini/config/agents
		for (const fs::path& root : roots) {
			for (const char* d : { ".agents", ".agent", "_agents", "_agent" }) scan_markdown(out, engine, root / d / "agents", "project", true);
		}
		scan_markdown(out, engine, home / ".gemini" / "config" / "agents", "global", true);
		scan_markdown(out, engine, home / ".agents" / "agents", "global", true);
	} else if (engine == "opencode") {
		for (const fs::path& root : roots) {
			for (const char* d : { "agent", "agents" }) scan_markdown(out, engine, root / ".opencode" / d, "project", false);
		}
		for (const char* d : { "agent", "agents" }) scan_markdown(out, engine, home / ".config" / "opencode" / d, "global", false);
	} else if (engine == "kiro") {
		for (const fs::path& root : roots) scan_kiro(out, root / ".kiro" / "agents", "project");
		scan_kiro(out, home / ".kiro" / "agents", "global");
	} else if (engine == "claude") {
		for (const fs::path& root : roots) scan_markdown(out, engine, root / ".claude" / "agents", "project", false);
		scan_markdown(out, engine, home / ".claude" / "agents", "global", false);
	}
	// a project's agent wins over a global one of the same name
	std::vector<NativeAgent> unique;
	std::set<std::string> seen;
	for (NativeAgent& a : out) {
		if (seen.insert(lower(a.name)).second) unique.push_back(std::move(a));
	}
	std::stable_sort(unique.begin(), unique.end(), [](const NativeAgent& a, const NativeAgent& b) { return lower(a.name) < lower(b.name); });
	return unique;
}

PersonaSetting parse_persona(std::string_view key) {
	PersonaSetting s;
	const std::string k = trim(key);
	if (k == "carry" || k == "carried") s.kind = PersonaKind::Carry;
	else if (k.starts_with("native:") && k.size() > 7) {
		s.kind = PersonaKind::Native;
		s.native = trim(std::string_view(k).substr(7));
	}
	return s;
}

std::string persona_key(const PersonaSetting& s) {
	switch (s.kind) {
	case PersonaKind::Auto: return {};
	case PersonaKind::Carry: return "carry";
	case PersonaKind::Native: return s.native.empty() ? std::string() : "native:" + s.native;
	}
	return {};
}

std::string tools_in_words(const std::vector<std::string>& tools) {
	std::vector<std::string> words;
	auto put = [&](const std::string& w) {
		if (std::find(words.begin(), words.end(), w) == words.end()) words.push_back(w);
	};
	for (const std::string& tool : tools) {
		if (tool == "Read" || tool == "NotebookRead") put("read files");
		else if (tool == "Grep" || tool == "Glob" || tool == "LS") put("search files");
		else if (tool == "Edit" || tool == "Write" || tool == "MultiEdit" || tool == "NotebookEdit") put("edit and create files");
		else if (tool == "Bash") put("run shell commands");
		else if (tool == "WebFetch" || tool == "WebSearch") put("use the web");
		else if (tool == "Agent" || tool == "Task") put("hand work to other bots");
		else if (tool.starts_with("mcp__")) {
			const std::string server = tool.substr(5, tool.find("__", 5) == std::string::npos ? std::string::npos : tool.find("__", 5) - 5);
			put("the " + server + " MCP tools");
		} else {
			put(tool);
		}
	}
	std::string out;
	for (const std::string& w : words) out += (out.empty() ? "" : ", ") + w;
	return out;
}

std::string definition_source(const Teammate& t) {
	if (editor_own(t)) return t.name.empty() ? std::string("this bot's definition") : "Odin's " + t.name;
	const std::string file = t.file.empty() ? t.id + ".md" : t.file.filename().string();
	if (t.scope == Scope::Plugin) return std::format("Claude {} ({} plugin)", file, t.plugin);
	return "Claude " + file;
}

std::string carried_definition(const Teammate& t, std::string_view prompt) {
	std::string out = std::format("<bot name=\"{}\" from=\"{}\">\n", t.name.empty() ? t.id : t.name, definition_source(t));
	out += std::format("For this whole session you are the bot \"{}\"{}. Its definition follows: act as it, in every turn.\n",
		t.name.empty() ? t.id : t.name, t.role.empty() ? std::string() : " (" + t.role + ")");
	if (!t.description.empty()) out += "\n## What you are for\n" + t.description + "\n";
	const std::string body = trim(prompt.empty() ? std::string_view(t.instructions) : prompt);
	if (!body.empty()) out += "\n## Your instructions\n" + body + "\n";
	if (!t.tools.empty()) {
		out += "\n## Your tools\nYou may only " + tools_in_words(t.tools) + ".";
		std::vector<std::string> never;
		const auto has = [&](std::initializer_list<const char*> names) {
			return std::any_of(names.begin(), names.end(), [&](const char* n) { return std::find(t.tools.begin(), t.tools.end(), n) != t.tools.end(); });
		};
		if (!has({ "Edit", "Write", "MultiEdit", "NotebookEdit" })) never.push_back("edit or create files");
		if (!has({ "Bash" })) never.push_back("run shell commands");
		if (!has({ "WebFetch", "WebSearch" })) never.push_back("use the web");
		if (!never.empty()) {
			std::string list;
			for (size_t i = 0; i < never.size(); ++i) list += (i == 0 ? "" : i + 1 == never.size() ? " or " : ", ") + never[i];
			out += " Never " + list + ", even when a tool for it is there.";
		}
		out += "\n";
	}
	out += "</bot>\n";
	return out;
}

PersonaPlan plan_persona(const Teammate& t, std::string_view engine, const std::vector<NativeAgent>& natives, std::string_view prompt, bool published) {
	PersonaPlan plan;
	const PersonaSetting s = parse_persona(t.persona);
	auto find = [&](std::string_view name) -> const NativeAgent* {
		const std::string want = lower(name);
		for (const NativeAgent& a : natives) {
			if (lower(a.name) == want) return &a;
		}
		return nullptr;
	};
	auto native = [&](const NativeAgent& a) {
		plan.kind = PersonaPlan::Kind::Native;
		plan.native = a.name;
		plan.label = std::format("persona: {}/{}", engine, a.name);
	};
	auto carry = [&] {
		plan.kind = PersonaPlan::Kind::Carried;
		plan.carried = carried_definition(t, prompt);
		plan.label = "carried from " + definition_source(t);
	};
	if (engine == "claude" || engine.empty()) {
		// Claude Code runs the bot itself (--agent <id>), or another of its agents when one is chosen
		if (s.kind == PersonaKind::Native && !s.native.empty() && lower(s.native) != lower(t.id)) {
			if (const NativeAgent* a = find(s.native)) {
				native(*a);
				plan.label = "persona: claude/" + a->name;
				return plan;
			}
			plan.note = std::format("Claude Code has no agent \"{}\" any more: the bot runs as itself", s.native);
		}
		plan.kind = PersonaPlan::Kind::Own;
		plan.native = t.id;
		plan.label = std::format("itself on Claude Code (--agent {})", t.id);
		return plan;
	}
	// Maestro is the face of every session: on another engine it carries nothing unless asked to
	if (t.orchestrator && s.kind == PersonaKind::Auto) {
		plan.kind = PersonaPlan::Kind::Own;
		plan.label = std::format("{}'s own agent (Maestro's rules are not carried)", engine);
		return plan;
	}
	if (s.kind == PersonaKind::Carry) {
		carry();
		return plan;
	}
	if (s.kind == PersonaKind::Native && !s.native.empty()) {
		if (const NativeAgent* a = find(s.native)) {
			native(*a);
			return plan;
		}
		carry();
		plan.note = std::format("{} has no agent \"{}\": its definition is carried instead", engine, s.native);
		return plan;
	}
	// Auto: the engine's agent of the bot's name (its id, or its display name as an id), else carried
	if (const NativeAgent* a = find(t.id); a && has_native_agents(engine)) {
		native(*a);
		return plan;
	}
	if (const NativeAgent* a = find(make_id(t.name)); a && has_native_agents(engine)) {
		native(*a);
		return plan;
	}
	// Kiro: the agent Odin published for the bot (its prompt in it)
	if (engine == "kiro" && published) {
		plan.kind = PersonaPlan::Kind::Native;
		plan.native = "odin-" + t.id;
		plan.label = "persona: kiro/odin-" + t.id + " (published by Odin)";
		return plan;
	}
	carry();
	return plan;
}

} // namespace ed::team
