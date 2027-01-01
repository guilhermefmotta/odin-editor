// Bots that really move between engines (bot_move.hpp)
#include "team/bot_move.hpp"

#include "core/json.hpp"

#include <algorithm>
#include <cctype>
#include <format>

namespace ed::team {

namespace {

std::string lower(std::string_view s) {
	std::string out(s);
	std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	return out;
}

bool word_char(std::string_view s, size_t i) {
	if (i >= s.size()) return false;
	const unsigned char c = static_cast<unsigned char>(s[i]);
	if (std::isalnum(c) || c == '_' || c == '-' || c >= 0x80) return true;
	// "CLAUDE.md", "gpt-5.3": a dot between word characters is part of the word
	return c == '.' && i > 0 && i + 1 < s.size() && std::isalnum(static_cast<unsigned char>(s[i - 1])) &&
		std::isalnum(static_cast<unsigned char>(s[i + 1]));
}

// where `word` (lower case) is in `hay` (lower case) as a whole word, from `from`; npos none
size_t find_word(std::string_view hay, std::string_view word, size_t from = 0) {
	if (word.empty()) return std::string_view::npos;
	for (size_t at = hay.find(word, from); at != std::string_view::npos; at = hay.find(word, at + 1)) {
		const bool start = at == 0 || !word_char(hay, at - 1);
		const bool end = !word_char(hay, at + word.size());
		if (start && end) return at;
	}
	return std::string_view::npos;
}

bool has_word(std::string_view hay, std::string_view word) { return find_word(hay, word) != std::string_view::npos; }

std::vector<std::string_view> split_lines(std::string_view text) {
	std::vector<std::string_view> out;
	size_t at = 0;
	while (at <= text.size()) {
		size_t nl = text.find('\n', at);
		if (nl == std::string_view::npos) nl = text.size();
		std::string_view line = text.substr(at, nl - at);
		if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
		out.push_back(line);
		if (nl == text.size()) break;
		at = nl + 1;
	}
	return out;
}

void add_unique(std::vector<std::string>& list, std::string v) {
	if (v.empty()) return;
	if (std::find(list.begin(), list.end(), v) == list.end()) list.push_back(std::move(v));
}

std::string short_engine(const std::vector<std::pair<std::string, std::string>>& names, const std::string& id) {
	for (const auto& [e, n] : names)
		if (e == id) return n;
	return id;
}

// replaces every whole-word, any-case `word` in `line` with `with`; true when one was
bool replace_word(std::string& line, std::string_view word, std::string_view with) {
	const std::string w = lower(word);
	bool any = false;
	size_t from = 0;
	for (;;) {
		const std::string low = lower(line);
		const size_t at = find_word(low, w, from);
		if (at == std::string::npos) break;
		line.replace(at, w.size(), with);
		from = at + with.size();
		any = true;
	}
	return any;
}

} // namespace

// ---------------------------------------------------------------- 1. skills

SkillUse skills_used(const Teammate& t, const std::vector<std::string>& known) {
	SkillUse use;
	if (!t.skills.empty()) {
		use.names = t.skills;
		use.how = "declared";
		return use;
	}
	const std::string hay = lower(t.instructions + "\n" + t.description);
	for (const std::string& name : known) {
		// a plugin's "kit:lint" is named "lint" in a prompt
		const std::string bare = name.substr(name.rfind(':') == std::string::npos ? 0 : name.rfind(':') + 1);
		if (bare.size() < 3) continue;
		const std::string w = lower(bare);
		// a compound name ("review-criteria") is a skill wherever it is written; a plain word ("review", "lint") only
		// where the prompt says it is one: "/lint", "`lint`", "the lint skill", "skill lint"
		const bool compound = w.find_first_of("-_") != std::string::npos && w.size() >= 6;
		bool named = compound && has_word(hay, w);
		for (size_t at = find_word(hay, w); !named && at != std::string::npos; at = find_word(hay, w, at + 1)) {
			const std::string_view before = std::string_view(hay).substr(0, at), after = std::string_view(hay).substr(at + w.size());
			named = before.ends_with("/") || (before.ends_with("`") && after.starts_with("`")) || before.ends_with("skill ") ||
				before.ends_with("skill: ") || after.starts_with(" skill");
		}
		if (named) add_unique(use.names, bare);
	}
	std::sort(use.names.begin(), use.names.end());
	if (!use.names.empty()) use.how = "detected";
	return use;
}

// ---------------------------------------------------------------- 2. redirects

std::string definition_name(std::string_view bot_id) {
	std::string out = "odin-";
	for (char c : bot_id) out += c == ':' ? '-' : c; // --agents names cannot hold ':'
	return out;
}

namespace {
// what Claude Code calls the bot by (subagent_type)
void add_call_names(std::vector<std::string>& names, const Teammate& t) {
	add_unique(names, t.id);
	if (t.scope == Scope::Plugin) {
		// "kit:lint": Claude Code takes the bare name too when no other agent has it
		if (const size_t colon = t.id.rfind(':'); colon != std::string::npos) add_unique(names, t.id.substr(colon + 1));
	} else {
		add_unique(names, definition_name(t.id)); // its real definition beside the relay: not for Claude Code's own calls
		add_unique(names, "odin:" + t.id); // the editor's plugin publishes its bots under its name
	}
}
} // namespace

std::vector<Redirect> redirects_for(const std::vector<Teammate>& team, const std::vector<std::pair<std::string, std::string>>& engine_names,
	const std::function<std::pair<std::string, std::string>(const Teammate&)>& runs_on) {
	std::vector<Redirect> out;
	for (const Teammate& t : team) {
		if (!t.enabled || t.orchestrator || t.engine.empty() || t.engine == "claude") continue;
		std::string model = t.model;
		if (runs_on) {
			const auto [engine, on] = runs_on(t);
			if (engine != t.engine) continue; // its engine is not there now: Claude Code runs it itself
			model = on;
		}
		Redirect r;
		r.id = t.id;
		r.name = t.name.empty() ? t.id : t.name;
		r.engine = t.engine;
		r.engine_name = short_engine(engine_names, t.engine);
		r.model = model;
		add_call_names(r.names, t);
		out.push_back(std::move(r));
	}
	return out;
}

std::vector<Redirect> benched_for(const std::vector<Teammate>& team, const std::set<std::string>& benched, std::string_view team_name) {
	std::vector<Redirect> out;
	for (const Teammate& t : team) {
		if (t.orchestrator || !benched.contains(t.id)) continue;
		Redirect r;
		r.id = t.id;
		r.name = t.name.empty() ? t.id : t.name;
		r.team = team_name.empty() ? std::string("the selected one") : std::string(team_name);
		add_call_names(r.names, t);
		out.push_back(std::move(r));
	}
	return out;
}

std::string redirects_json(const std::vector<Redirect>& list) {
	Json bots = Json::array();
	for (const Redirect& r : list) {
		Json names = Json::array();
		for (const std::string& n : r.names) names.push(n);
		Json bot = Json::object({ { "id", r.id }, { "name", r.name }, { "names", std::move(names) }, { "engine", r.engine },
			{ "engine_name", r.engine_name }, { "model", r.model } });
		if (!r.team.empty()) bot.set("team", r.team);
		bots.push(std::move(bot));
	}
	return Json::object({ { "version", 1 }, { "bots", std::move(bots) } }).dump() + "\n";
}

std::vector<Redirect> parse_redirects(std::string_view json) {
	std::vector<Redirect> out;
	const auto v = Json::parse(json);
	if (!v || !v->is_object()) return out;
	for (const Json& b : (*v)["bots"].items()) {
		Redirect r;
		r.id = b["id"].as_string();
		r.name = b["name"].as_string();
		r.engine = b["engine"].as_string();
		r.engine_name = b["engine_name"].as_string();
		r.model = b["model"].as_string();
		r.team = b["team"].as_string();
		for (const Json& n : b["names"].items())
			if (n.is_string()) add_unique(r.names, n.as_string());
		if (r.id.empty()) continue;
		add_unique(r.names, r.id);
		out.push_back(std::move(r));
	}
	return out;
}

const Redirect* redirect_for(const std::vector<Redirect>& list, std::string_view subagent_type) {
	if (subagent_type.empty()) return nullptr;
	for (const Redirect& r : list) {
		for (const std::string& n : r.names)
			if (n == subagent_type) return &r;
	}
	return nullptr;
}

namespace {
std::string run_text(const Redirect& r) {
	return r.engine_name + (r.model.empty() ? std::string() : " (" + r.model + ")");
}
} // namespace

std::string redirect_reason(const Redirect& r) {
	if (!r.team.empty())
		return std::format(
			"{} is not in the team {} the user selected in Odin, so it must not be called in this session. Do the step with a bot of "
			"the team on your roster (or yourself when it is small), or tell the user that {} belongs to another team.",
			r.id, r.team, r.name);
	return std::format(
		"{} is assigned to {} in Odin, so it must not run as a Claude Code sub-agent here (that would run it on Claude). "
		"Call Odin's MCP tool `delegate` instead (mcp__plugin_odin_odin__delegate, or mcp__odin__delegate) with "
		"{{\"teammate\": \"{}\", \"task\": <the same prompt you gave this Agent call, verbatim>}} and use its report as this "
		"sub-agent's result. Odin runs it on {}.",
		r.id, run_text(r), r.id, run_text(r));
}

std::string redirect_hook_output(std::string_view redirects, std::string_view input, bool editor_running) {
	const auto v = Json::parse(input);
	if (!v || !v->is_object()) return {};
	const std::string& tool = (*v)["tool_name"].as_string();
	if (tool != "Task" && tool != "Agent") return {};
	const std::vector<Redirect> list = parse_redirects(redirects);
	const Redirect* r = redirect_for(list, (*v)["tool_input"]["subagent_type"].as_string());
	if (!r) return {};
	if (!editor_running && r->team.empty()) return {}; // nobody to take the delegation: the native call goes on (out of the team: denied still)
	return Json::object({ { "hookSpecificOutput", Json::object({ { "hookEventName", "PreToolUse" }, { "permissionDecision", "deny" },
								  { "permissionDecisionReason", redirect_reason(*r) } }) } })
			   .dump() +
		"\n";
}

std::string relay_prompt(const Redirect& r) {
	return std::format(
		"You are a relay for the bot {} ({}), which the user runs on {} through Odin. Do not do the task yourself.\n"
		"1. Call Odin's MCP tool `delegate` (mcp__plugin_odin_odin__delegate or mcp__odin__delegate) with teammate=\"{}\", "
		"task = the whole task you were given, verbatim, and wait=true.\n"
		"2. If it answers with an id instead of the report, call delegation_result with that id until it is done.\n"
		"3. Return its report exactly as it came, its STATUS line included.\n"
		"If Odin's delegate tool is not available, answer only: \"STATUS: BLOCKED - {} runs on {} in Odin and Odin's delegate tool is "
		"not available in this session.\"",
		r.name, r.id, run_text(r), r.id, r.id, run_text(r));
}

namespace {
Json relay_tools() {
	Json tools = Json::array();
	for (const char* prefix : { "mcp__plugin_odin_odin__", "mcp__odin__" })
		for (const char* tool : { "delegate", "delegation_status", "delegation_result" }) tools.push(std::string(prefix) + tool);
	return tools;
}
std::string relay_description(const Redirect& r) {
	return std::format("{} runs on {} through Odin: this relays the task to it and returns its report.", r.name, run_text(r));
}
} // namespace

std::string with_relays(std::string_view agents_json, const std::vector<Redirect>& list) {
	auto v = Json::parse(agents_json);
	Json out = v && v->is_object() ? std::move(*v) : Json::object();
	for (const Redirect& r : list) {
		if (r.id.find(':') != std::string::npos) continue; // a plugin's agent: --agents names cannot hold ':' (the hook covers it)
		out.set(r.id, Json::object({ { "description", relay_description(r) }, { "prompt", relay_prompt(r) }, { "model", "haiku" },
							  { "tools", relay_tools() } }));
	}
	return out.dump();
}

std::string with_definitions(std::string_view agents_json, const std::vector<BotDefinition>& bots) {
	auto v = Json::parse(agents_json);
	Json out = v && v->is_object() ? std::move(*v) : Json::object();
	for (const BotDefinition& b : bots) {
		Json agent = Json::object({ { "description", std::format("{} itself on Claude Code, started by Odin only: call `{}` instead.", b.name, b.id) }, { "prompt", b.prompt } });
		if (!b.tools.empty()) {
			Json tools = Json::array();
			for (const std::string& t : b.tools) tools.push(t);
			agent.set("tools", std::move(tools));
		}
		if (!b.model.empty()) agent.set("model", b.model);
		out.set(definition_name(b.id), std::move(agent));
	}
	return out.dump();
}

std::string relay_markdown(const Redirect& r) {
	std::string tools;
	const Json list = relay_tools(); // (kept: a loop over a temporary's member reads freed memory)
	for (const Json& t : list.items()) tools += (tools.empty() ? "" : ", ") + t.as_string();
	return std::format("---\nname: {}\ndescription: {}\ntools: {}\nmodel: haiku\n---\n\n{}\n", r.id, Json::quote(relay_description(r)), tools, relay_prompt(r));
}

std::vector<std::string> native_call_warnings(const Teammate& t, const std::string& assigned_engine, const std::string& assigned_name,
	const std::vector<NativeCaller>& callers) {
	std::vector<std::string> out;
	if (t.orchestrator) return out;
	const std::string id = lower(t.id), name = lower(t.name);
	for (const NativeCaller& c : callers) {
		if (c.engine == assigned_engine || c.engine == "claude") continue; // Claude Code's calls are redirected (the hook)
		const bool has = std::any_of(c.agents.begin(), c.agents.end(), [&](const std::string& a) {
			const std::string l = lower(a);
			return l == id || l == "odin-" + id || (!name.empty() && l == name);
		});
		if (has)
			out.push_back(std::format("Called natively by {}, it runs there, not on {}: Odin cannot redirect {}'s own sub-agent calls.", c.engine_name,
				assigned_name, c.engine_name));
	}
	return out;
}

// ---------------------------------------------------------------- 3. workflow docs

std::vector<std::string> run_vocabulary(const std::vector<std::pair<std::string, std::string>>& engines, const std::vector<std::string>& models) {
	std::vector<std::string> out;
	for (const auto& [id, name] : engines) {
		add_unique(out, lower(id));
		add_unique(out, lower(name));
		if (const size_t sp = name.find(' '); sp != std::string::npos) add_unique(out, lower(name.substr(0, sp)));
	}
	for (const std::string& m : models) add_unique(out, lower(m));
	for (const char* w : { "claude", "claude code", "codex", "gemini", "antigravity", "kiro", "opencode", "opus", "sonnet", "haiku", "fable", "astra", "gpt" })
		add_unique(out, w);
	std::erase_if(out, [](const std::string& w) { return w.size() < 2; });
	return out;
}

namespace {

// the words a run is written with in a document: the model, the engine's name, its first word, its id
std::vector<std::string> engine_words(const RunNames& r) {
	std::vector<std::string> out;
	add_unique(out, lower(r.engine_name));
	if (const size_t sp = r.engine_name.find(' '); sp != std::string::npos) add_unique(out, lower(r.engine_name.substr(0, sp)));
	add_unique(out, lower(r.engine));
	return out;
}

bool mentions_bot(std::string_view low_line, const Teammate& t) {
	if (has_word(low_line, lower(t.id))) return true;
	return !t.name.empty() && lower(t.name) != lower(t.id) && t.name.size() >= 3 && has_word(low_line, lower(t.name));
}

} // namespace

std::vector<LineEdit> drift_edits(std::string_view doc, const Teammate& t, const RunNames& before, const RunNames& after) {
	std::vector<LineEdit> out;
	if (before.engine == after.engine && lower(before.model) == lower(after.model)) return out;
	const std::vector<std::string_view> lines = split_lines(doc);
	const std::vector<std::string> old_engine = engine_words(before);
	const std::string old_model = lower(before.model);
	const bool engine_changed = before.engine != after.engine;
	for (size_t i = 0; i < lines.size(); ++i) {
		const std::string low = lower(lines[i]);
		if (!mentions_bot(low, t)) continue;
		const bool has_model = !old_model.empty() && has_word(low, old_model);
		bool has_engine = false;
		for (const std::string& w : old_engine) has_engine = has_engine || has_word(low, w);
		if (!has_model && !(engine_changed && has_engine)) continue;
		std::string line(lines[i]);
		if (engine_changed && has_engine) {
			// the longest name first ("Claude Code" before "Claude")
			std::vector<std::string> words = old_engine;
			std::sort(words.begin(), words.end(), [](const std::string& a, const std::string& b) { return a.size() > b.size(); });
			for (const std::string& w : words)
				if (replace_word(line, w, after.engine_name)) break;
		}
		if (has_model) {
			std::string with = after.model.empty() ? std::string("default model") : after.model;
			// no engine written on the line: the model says where it runs now
			if (engine_changed && !has_engine) with = after.model.empty() ? after.engine_name : after.model + " (" + after.engine_name + ")";
			replace_word(line, old_model, with);
		}
		if (line != lines[i]) out.push_back({ i + 1, std::string(lines[i]), line });
	}
	return out;
}

std::string apply_edits(std::string_view doc, const std::vector<LineEdit>& edits) {
	std::string out;
	size_t at = 0, n = 0;
	while (at <= doc.size()) {
		size_t nl = doc.find('\n', at);
		const bool last = nl == std::string_view::npos;
		if (last) nl = doc.size();
		std::string_view line = doc.substr(at, nl - at);
		const bool cr = !line.empty() && line.back() == '\r';
		if (cr) line.remove_suffix(1);
		++n;
		const auto e = std::find_if(edits.begin(), edits.end(), [&](const LineEdit& x) { return x.line == n && x.before == line; });
		out += e != edits.end() ? std::string_view(e->after) : line;
		if (cr) out += '\r';
		if (last) break;
		out += '\n';
		at = nl + 1;
	}
	return out;
}

std::string edits_diff(const std::string& path, const std::vector<LineEdit>& edits) {
	if (edits.empty()) return {};
	std::string out = std::format("--- {}\n+++ {}\n", path, path);
	for (const LineEdit& e : edits) out += std::format("@@ -{0} +{0} @@\n-{1}\n+{2}\n", e.line, e.before, e.after);
	return out;
}

namespace {

constexpr const char* kNegations[] = { "no", "not", "never", "don't", "dont", "avoid", "forbidden", "não", "nao", "nunca", "sem", "proibido", "jamais", "evite", "nada de" };
constexpr const char* kOnly[] = { "only", "always", "must", "somente", "apenas", "sempre", "exclusively", "só" };
constexpr const char* kStop[] = { "the", "a", "an", "o", "os", "as", "de", "do", "da", "dos", "das", "bot", "bots", "agent", "agents", "agente", "agentes",
	"any", "all", "its", "their", "seu", "sua", "um", "uma", "and", "e", "or", "ou", "reviews", "review" };

bool is_stop(std::string_view w) {
	for (const char* s : kStop)
		if (w == s) return true;
	return false;
}

} // namespace

std::vector<EngineRule> parse_engine_rules(std::string_view doc, const std::vector<std::string>& vocabulary) {
	std::vector<EngineRule> out;
	const std::vector<std::string_view> lines = split_lines(doc);
	for (size_t i = 0; i < lines.size(); ++i) {
		const std::string low = lower(lines[i]);
		std::vector<std::string> tokens;
		size_t first_token = std::string::npos, last_token = 0;
		for (const std::string& v : vocabulary) {
			const size_t at = find_word(low, v);
			if (at == std::string::npos) continue;
			add_unique(tokens, v);
			first_token = std::min(first_token, at);
			last_token = std::max(last_token, at + v.size());
		}
		if (tokens.empty()) continue;
		// "claude code" and "claude" both found: the longer one is enough
		std::erase_if(tokens, [&](const std::string& t) {
			return std::any_of(tokens.begin(), tokens.end(), [&](const std::string& o) { return o != t && o.size() > t.size() && has_word(o, t); });
		});
		bool negative = false, only = false;
		for (const char* w : kNegations) {
			const size_t at = find_word(low, w);
			if (at == std::string::npos || at > first_token) continue; // the negation comes before the engine it rules out
			// "no" alone is Portuguese's "in the" too ("rode no Codex"): only "no <engine...> for/para"
			if (std::string_view(w) == "no") {
				const size_t for_at = std::min(find_word(low, "for", last_token), find_word(low, "para", last_token));
				if (at + 3 != first_token || for_at == std::string::npos) continue;
			}
			negative = true;
		}
		if (!negative)
			for (const char* w : kOnly) only = only || has_word(low, w);
		if (!negative && !only) continue;
		EngineRule r;
		r.line = i + 1;
		r.text = std::string(lines[i]);
		(negative ? r.forbidden : r.required) = tokens;
		// who it is for: the words after "for" / "para" / "pro" (after the engines named), to the end of the clause
		size_t subject_at = std::string::npos;
		for (const char* w : { "for", "para", "pro", "pra" }) {
			const size_t at = find_word(low, w, last_token);
			if (at != std::string::npos && at < subject_at) subject_at = at + std::string_view(w).size();
		}
		if (subject_at != std::string::npos) {
			std::string word;
			auto flush = [&] {
				if (word.size() >= 3 && !is_stop(word) && !has_word(lower(std::string(word)), "code")) add_unique(r.subject, word);
				word.clear();
			};
			for (size_t k = subject_at; k < low.size(); ++k) {
				const char c = low[k];
				if (c == '.' || c == ';' || c == ',' || c == ')' || c == ':' || c == '(') {
					if (!word_char(low, k)) break;
				}
				if (word_char(low, k)) word += c;
				else flush();
			}
			flush();
		}
		out.push_back(std::move(r));
	}
	return out;
}

bool rule_applies(const EngineRule& rule, const Teammate& t) {
	if (rule.subject.empty()) return true;
	const std::string hay = lower(t.id + " " + t.name + " " + t.role);
	for (const std::string& s : rule.subject) {
		// "adversary" / "adversário" / "adversaries": the first letters are enough
		const std::string stem = s.substr(0, std::min<size_t>(s.size(), 6));
		if (hay.find(stem) != std::string::npos) return true;
	}
	return false;
}

std::vector<EngineRule> rule_violations(const std::vector<EngineRule>& rules, const Teammate& t, const RunNames& run) {
	std::vector<EngineRule> out;
	const std::string engine = lower(run.engine), name = lower(run.engine_name), model = lower(run.model);
	auto matches = [&](const std::string& token) {
		if (token == engine || token == name) return true;
		if (!model.empty() && (model == token || model.find(token) != std::string::npos)) return true;
		if (!name.empty() && has_word(name, token)) return true; // "claude" in "claude code"
		return token.find(' ') != std::string::npos && token == name;
	};
	for (const EngineRule& r : rules) {
		if (!rule_applies(r, t)) continue;
		bool broken = std::any_of(r.forbidden.begin(), r.forbidden.end(), matches);
		if (!r.required.empty() && std::none_of(r.required.begin(), r.required.end(), matches)) broken = true;
		if (broken) out.push_back(r);
	}
	return out;
}

// ---------------------------------------------------------------- 4. test runs

std::string input_hash(std::string_view input) {
	uint64_t h = 1469598103934665603ull;
	for (char c : input) h = (h ^ static_cast<unsigned char>(c)) * 1099511628211ull;
	return std::format("{:016x}", h);
}

std::string input_title(std::string_view input) {
	size_t a = 0;
	while (a < input.size() && std::isspace(static_cast<unsigned char>(input[a]))) ++a;
	std::string line(input.substr(a, input.find('\n', a) == std::string_view::npos ? std::string_view::npos : input.find('\n', a) - a));
	while (!line.empty() && std::isspace(static_cast<unsigned char>(line.back()))) line.pop_back();
	if (line.size() > 80) {
		size_t cut = 77;
		while (cut > 0 && (static_cast<unsigned char>(line[cut]) & 0xC0) == 0x80) --cut; // not inside a character
		line = line.substr(0, cut) + "...";
	}
	return line.empty() ? std::string("(empty sample)") : line;
}

std::string test_run_prompt(std::string_view bot_prompt, const std::vector<std::pair<std::string, std::string>>& skills, std::string_view input) {
	std::string out = "This is a TEST RUN of a bot: do its job on the sample below once and write its usual report (end with its STATUS line). "
					  "Change nothing: read only.\n\n# The bot\n";
	out += bot_prompt;
	if (!skills.empty()) {
		out += "\n\n# Its skills (loaded for this run)\n";
		for (const auto& [name, text] : skills) out += std::format("\n## Skill: {}\n{}\n", name, text);
	}
	out += "\n\n# The sample\n";
	out += input;
	out += "\n";
	return out;
}

std::string test_runs_json(const std::vector<TestRun>& runs) {
	Json list = Json::array();
	for (const TestRun& r : runs) {
		Json skills = Json::array();
		for (const std::string& s : r.skills) skills.push(s);
		list.push(Json::object({ { "bot", r.bot }, { "engine", r.engine }, { "engine_name", r.engine_name }, { "model", r.model }, { "effort", r.effort },
			{ "input_hash", r.input_hash }, { "input_title", r.input_title }, { "report", r.report }, { "error", r.error },
			{ "skills", std::move(skills) }, { "time", static_cast<long long>(r.time) }, { "ok", r.ok } }));
	}
	return Json::object({ { "runs", std::move(list) } }).dump() + "\n";
}

std::vector<TestRun> parse_test_runs(std::string_view json) {
	std::vector<TestRun> out;
	const auto v = Json::parse(json);
	if (!v || !v->is_object()) return out;
	for (const Json& j : (*v)["runs"].items()) {
		TestRun r;
		r.bot = j["bot"].as_string();
		r.engine = j["engine"].as_string();
		r.engine_name = j["engine_name"].as_string();
		r.model = j["model"].as_string();
		r.effort = j["effort"].as_string();
		r.input_hash = j["input_hash"].as_string();
		r.input_title = j["input_title"].as_string();
		r.report = j["report"].as_string();
		r.error = j["error"].as_string();
		for (const Json& s : j["skills"].items())
			if (s.is_string()) r.skills.push_back(s.as_string());
		r.time = static_cast<int64_t>(j["time"].as_number());
		r.ok = j["ok"].as_bool();
		out.push_back(std::move(r));
	}
	return out;
}

std::optional<TestRun> previous_run(const std::vector<TestRun>& runs, std::string_view hash, std::string_view engine) {
	const TestRun* best = nullptr;
	for (const TestRun& r : runs) {
		if (r.input_hash != hash || r.engine == engine) continue;
		if (!best || r.time >= best->time) best = &r;
	}
	if (!best) return std::nullopt;
	return *best;
}

std::vector<TestRun> with_run(std::vector<TestRun> runs, TestRun run, size_t keep) {
	std::erase_if(runs, [&](const TestRun& r) { return r.engine == run.engine && r.input_hash == run.input_hash && r.model == run.model; });
	runs.push_back(std::move(run));
	std::stable_sort(runs.begin(), runs.end(), [](const TestRun& a, const TestRun& b) { return a.time > b.time; });
	if (runs.size() > keep) runs.resize(keep);
	return runs;
}

} // namespace ed::team
