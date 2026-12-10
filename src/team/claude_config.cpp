#include "team/claude_config.hpp"

#include "core/json.hpp"

#include <algorithm>
#include <cstdlib>
#include <format>
#include <fstream>
#include <set>
#include <sstream>

namespace ed::team {

namespace {

bool read_file(const fs::path& file, std::string& out) {
	std::ifstream in(file, std::ios::binary);
	if (!in) return false;
	std::ostringstream ss;
	ss << in.rdbuf();
	out = ss.str();
	return true;
}

std::vector<fs::path> files_in(const fs::path& dir, std::string_view ext) {
	std::vector<fs::path> out;
	std::error_code error;
	if (!fs::is_directory(dir, error)) return out;
	for (const auto& e : fs::directory_iterator(dir, error)) {
		std::error_code ec;
		if (!e.is_regular_file(ec)) continue;
		const std::string name = e.path().filename().string();
		if (e.path().extension() == ext && !name.ends_with(".memory.md")) out.push_back(e.path());
	}
	std::sort(out.begin(), out.end());
	return out;
}

std::vector<fs::path> dirs_in(const fs::path& dir) {
	std::vector<fs::path> out;
	std::error_code error;
	if (!fs::is_directory(dir, error)) return out;
	for (const auto& e : fs::directory_iterator(dir, error)) {
		std::error_code ec;
		if (e.is_directory(ec)) out.push_back(e.path());
	}
	std::sort(out.begin(), out.end());
	return out;
}

std::string cut(std::string text, size_t max) {
	for (char& c : text) {
		if (c == '\n' || c == '\r' || c == '\t') c = ' ';
	}
	if (text.size() <= max) return text;
	size_t at = max;
	while (at > 0 && (static_cast<unsigned char>(text[at]) & 0xC0) == 0x80) --at;
	return text.substr(0, at) + "\xE2\x80\xA6";
}

std::optional<Json> read_json(const fs::path& file) {
	std::string text;
	if (!read_file(file, text)) return std::nullopt;
	return Json::parse(text);
}

// a SKILL.md: its frontmatter's name and description (the folder's name when it has none)
std::optional<Skill> read_skill(const fs::path& dir, const std::string& source) {
	std::string text;
	if (!read_file(dir / "SKILL.md", text)) return std::nullopt;
	Skill s;
	s.source = source;
	s.name = dir.filename().string();
	// the same frontmatter reader as agents: a skill's keys are a subset
	std::string md = text;
	if (const auto t = parse_markdown(md)) {
		if (!t->id.empty()) s.name = t->id;
		s.description = t->description;
	}
	return s;
}

void agents_from(const fs::path& dir, Scope scope, const std::string& plugin, std::vector<Teammate>& out) {
	for (const fs::path& file : files_in(dir, ".md")) {
		std::string text;
		if (!read_file(file, text)) continue;
		auto t = parse_markdown(text);
		if (!t || t->description.empty()) continue; // Claude Code needs both a name and a description
		t->file = file;
		t->scope = scope;
		t->plugin = plugin;
		if (!plugin.empty()) t->id = plugin + ":" + t->id;
		if (t->emoji.empty()) t->emoji = "\xE2\x9C\xA8";
		out.push_back(std::move(*t));
	}
}

} // namespace

fs::path claude_dir(const fs::path& home) {
	if (const char* d = std::getenv("CLAUDE_CONFIG_DIR"); d && *d) return fs::path(d);
	return home / ".claude";
}

fs::path claude_json(const fs::path& home) {
	if (const char* d = std::getenv("CLAUDE_CONFIG_DIR"); d && *d) return fs::path(d) / ".claude.json";
	return home / ".claude.json";
}

ClaudeSetup discover(const fs::path& dir, const fs::path& json_file, const std::vector<fs::path>& project_roots, std::string_view own_plugin) {
	ClaudeSetup setup;
	std::vector<Teammate> plugin_agents, user_agents, project_agents;
	// the plugins installed and enabled (settings.json enabledPlugins; listed and not disabled)
	std::set<std::string> mcp;
	const auto installed = read_json(dir / "plugins" / "installed_plugins.json");
	const auto settings = read_json(dir / "settings.json");
	if (installed && (*installed)["plugins"].is_object()) {
		for (const auto& [key, entries] : (*installed)["plugins"].members()) {
			const std::string plugin = key.substr(0, key.find('@'));
			// the editor's own (by its full key: another "odin" plugin is not ours), and its name of before the rename
			if (plugin.empty() || key == own_plugin || plugin == "custom-editor-events") continue;
			if (settings) {
				const Json& enabled = (*settings)["enabledPlugins"][key];
				if (enabled.is_bool() && !enabled.as_bool()) continue;
			}
			for (const Json& entry : entries.items()) {
				const fs::path path = entry["installPath"].as_string();
				if (path.empty()) continue;
				agents_from(path / "agents", Scope::Plugin, plugin, plugin_agents);
				for (const fs::path& s : dirs_in(path / "skills")) {
					if (auto skill = read_skill(s, plugin)) {
						skill->name = plugin + ":" + skill->name;
						setup.skills.push_back(std::move(*skill));
					}
				}
				if (const auto m = read_json(path / ".mcp.json")) {
					const Json& servers = (*m)["mcpServers"].is_object() ? (*m)["mcpServers"] : *m;
					for (const auto& [name, v] : servers.members())
						if (v.is_object()) mcp.insert(name + " (" + plugin + ")");
				}
				break; // one install of a plugin
			}
		}
	}
	agents_from(dir / "agents", Scope::User, {}, user_agents);
	for (const fs::path& s : dirs_in(dir / "skills")) {
		if (auto skill = read_skill(s, "user")) setup.skills.push_back(std::move(*skill));
	}
	for (const fs::path& root : project_roots) {
		agents_from(root / ".claude" / "agents", Scope::Project, {}, project_agents);
		for (const fs::path& s : dirs_in(root / ".claude" / "skills")) {
			if (auto skill = read_skill(s, "project")) setup.skills.push_back(std::move(*skill));
		}
		if (const auto m = read_json(root / ".mcp.json"))
			for (const auto& [name, v] : (*m)["mcpServers"].members()) mcp.insert(name);
	}
	// MCP servers of the user and of each project in ~/.claude.json
	if (const auto j = read_json(json_file)) {
		for (const auto& [name, v] : (*j)["mcpServers"].members()) mcp.insert(name);
		const Json& projects = (*j)["projects"];
		for (const fs::path& root : project_roots) {
			const Json& p = projects[root.generic_string()];
			for (const auto& [name, v] : p["mcpServers"].members()) mcp.insert(name);
		}
	}
	// Claude Code's precedence: a project's agent over the user's over a plugin's (same name)
	auto add = [&](std::vector<Teammate>& from) {
		for (Teammate& t : from) {
			const auto same = std::find_if(setup.agents.begin(), setup.agents.end(), [&](const Teammate& o) { return o.id == t.id; });
			if (same != setup.agents.end()) *same = std::move(t);
			else setup.agents.push_back(std::move(t));
		}
	};
	add(plugin_agents);
	add(user_agents);
	add(project_agents);
	setup.mcp_servers.assign(mcp.begin(), mcp.end());
	return setup;
}

Look assign_look(std::string_view id, const std::vector<Look>& taken) {
	static const char* const kColors[] = { "#a78bfa", "#f5b947", "#fb923c", "#f472b6", "#f87171", "#4ade80", "#38bdf8", "#e879f9",
		"#2dd4bf", "#facc15", "#60a5fa", "#fb7185", "#a3e635", "#c084fc", "#fdba74", "#67e8f9" };
	const auto& all = mascots();
	uint64_t h = 1469598103934665603ull; // FNV-1a: the same name, the same face, everywhere
	for (char c : id) h = (h ^ static_cast<unsigned char>(c)) * 1099511628211ull;
	const size_t nm = all.size(), nc = std::size(kColors);
	for (size_t step = 0; step < nm * nc; ++step) {
		const size_t k = static_cast<size_t>(h % (nm * nc)) + step;
		Look look{ all[(k / nc) % nm].id, kColors[k % nc] };
		if (std::none_of(taken.begin(), taken.end(), [&](const Look& t) { return t.mascot == look.mascot && t.color == look.color; })) return look;
	}
	return { all[h % nm].id, kColors[h % nc] };
}

std::string maestro_section(const std::vector<Teammate>& roster, const std::vector<Skill>& skills, const std::vector<std::string>& mcp_servers,
	std::string_view prefix) {
	constexpr size_t kAgents = 60, kSkills = 50, kDescription = 220;
	std::string out = "## Your team\nDelegate with the Agent tool, subagent_type = the name in backticks, exactly.\n";
	struct Group {
		const char* title;
		std::vector<const Teammate*> list;
	};
	Group groups[] = { { "The user's own agents (~/.claude/agents)", {} }, { "This project's agents (.claude/agents)", {} },
		{ "From the user's plugins", {} }, { "The editor's teammates", {} } };
	size_t listed = 0, left = 0;
	for (const Teammate& t : roster) {
		if (t.orchestrator || !t.enabled) continue;
		if (listed >= kAgents) {
			++left;
			continue;
		}
		++listed;
		switch (t.scope) {
		case Scope::User: groups[0].list.push_back(&t); break;
		case Scope::Project: groups[1].list.push_back(&t); break;
		case Scope::Plugin: groups[2].list.push_back(&t); break;
		default: groups[3].list.push_back(&t); break;
		}
	}
	for (const Group& g : groups) {
		if (g.list.empty()) continue;
		out += std::format("\n### {}\n", g.title);
		for (const Teammate* t : g.list) {
			const std::string name = editor_own(*t) ? std::string(prefix) + t->id : t->id;
			std::string runs;
			if (!t->engine.empty() || !t->model.empty())
				runs = std::format(" [{}{}{}]", t->engine.empty() ? std::string() : "engine: " + t->engine, !t->engine.empty() && !t->model.empty() ? ", " : "",
					t->model.empty() ? std::string() : "model: " + t->model);
			out += std::format("- `{}` {}{}{}: {}\n", name, t->emoji.empty() ? "" : t->emoji + " ", t->name, runs, cut(t->description, kDescription));
		}
	}
	if (listed == 0) out += "\n(no agent yet besides you: do the work yourself and offer to draft teammates for the recurring parts)\n";
	if (left > 0) out += std::format("\n…and {} more agents (Claude Code lists them all to you).\n", left);
	if (!skills.empty()) {
		out += "\n## The user's skills (Skill tool)\n";
		for (size_t i = 0; i < skills.size() && i < kSkills; ++i) out += std::format("- {}: {}\n", skills[i].name, cut(skills[i].description, 160));
		if (skills.size() > kSkills) out += std::format("…and {} more.\n", skills.size() - kSkills);
	}
	if (!mcp_servers.empty()) {
		out += "\n## MCP servers the user has\n";
		std::string names;
		for (const auto& m : mcp_servers) names += (names.empty() ? "" : ", ") + m;
		out += names + "\n";
	}
	out += delegation_section(roster, prefix);
	out += "\nThe user's CLAUDE.md files, permissions and output style are Claude Code's own settings, already in effect: follow them; "
		   "they are not repeated here.\n";
	return out;
}

std::string delegation_section(const std::vector<Teammate>& roster, std::string_view prefix) {
	std::vector<const Teammate*> other;
	for (const Teammate& t : roster) {
		if (t.enabled && !t.orchestrator && !t.engine.empty() && t.engine != "claude") other.push_back(&t);
	}
	std::string out = "\n## Delegating across engines (the editor's MCP tools)\n"
					  "- Same engine as you (Claude Code): prefer your native Agent tool; it is cheaper and shares your context.\n"
					  "- Another engine or model (a teammate marked [engine: ...], or the user asks for Codex, Gemini, a model like astra): call "
					  "`delegate` {teammate, task, context?, files?, wait?, engine?, model?}. The teammate runs as its own headless session on its "
					  "engine in your folder, the user sees it as that teammate's bubble and in the flow graph, and you get its report back "
					  "(files changed, cost, its STATUS line). Give it a self-contained task and a short context (decisions, constraints), "
					  "never your whole transcript; it reads the code itself. wait=false returns an id: delegation_status / delegation_result / "
					  "delegation_cancel.\n"
					  "- Several engines on the same task (two plans, a dual review): delegate to each (wait=false), then compare the reports; or "
					  "`run_flow` a flow the user has (.odin/flows/*.yml; run_flow without a name lists them: feature, compare-plans, dual-review, bugfix).\n"
					  "- Read the STATUS line of each report and act on it as the user's workflow says.\n"
					  "- Talking to a teammate (a question, a file to look at) or lining work up for it: `message_agent` {to, text, "
					  "expect_reply?} (its running session gets it, else its queue starts one), `reply` {message_id, text}, `inbox_agent`; "
					  "`queue_task` {to, task, priority?, after?} and `queue_status`. Keep such conversations short: they are limited.\n";
	if (!other.empty()) {
		out += "Teammates on other engines:";
		for (size_t i = 0; i < other.size() && i < 20; ++i) {
			const Teammate* t = other[i];
			const std::string name = editor_own(*t) ? std::string(prefix) + t->id : t->id;
			out += std::format(" `{}` ({}{}){}", name, t->engine, t->model.empty() ? "" : ", " + t->model, i + 1 < other.size() && i + 1 < 20 ? ";" : ".");
		}
		out += "\n";
	}
	return out;
}

} // namespace ed::team
