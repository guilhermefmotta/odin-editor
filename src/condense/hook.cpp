#include "condense/hook.hpp"
#include "condense/condense.hpp"

#include "core/json.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>

namespace ed::condense {

namespace {

bool one_of(std::string_view s, std::initializer_list<std::string_view> list) { return std::find(list.begin(), list.end(), s) != list.end(); }

// shell builtins and wrappers: never rewritten (they change the shell itself, or run another program the
// way they like)
bool builtin(std::string_view p) {
	return one_of(p, { "cd", "export", "source", ".", "eval", "exec", "set", "unset", "alias", "unalias", "echo", "printf", "test", "[", "read", "pwd",
						 "true", "false", "exit", "return", "shift", "trap", "ulimit", "umask", "wait", "type", "command", "builtin", "local", "declare",
						 "typeset", "readonly", "hash", "jobs", "fg", "bg", "kill", "let", "env", "sudo", "doas", "nohup", "xargs", "time", "nice", "timeout",
						 "watch", "history", "getopts", "break", "continue", "disown", "suspend", "shopt", "enable", "mapfile", "readarray", "pushd",
						 "popd", "dirs", ":" });
}

bool keyword(std::string_view w) {
	return one_of(w, { "if", "then", "else", "elif", "fi", "for", "while", "until", "do", "done", "case", "esac", "function", "select", "coproc", "!",
						 "[[", "]]", "{", "}", "in" });
}

bool assignment(std::string_view w) {
	const size_t eq = w.find('=');
	if (eq == std::string_view::npos || eq == 0) return false;
	if (!(std::isalpha(static_cast<unsigned char>(w[0])) || w[0] == '_')) return false;
	for (size_t i = 1; i < eq; ++i)
		if (!(std::isalnum(static_cast<unsigned char>(w[i])) || w[i] == '_')) return false;
	return true;
}

struct Word {
	size_t begin = 0, end = 0;
	std::string value;
	bool dynamic = false; // $VAR, a glob: its value is the shell's
	bool redirect = false; // 2>&1
};

std::string_view trimmed(std::string_view s) {
	while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
	while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
	return s;
}

} // namespace

bool split_command(std::string_view line, std::vector<Part>& parts) {
	parts.clear();
	std::vector<Word> words;
	auto end_segment = [&](size_t at, bool last_of_pipeline) {
		size_t k = 0;
		while (k < words.size() && (assignment(words[k].value) && !words[k].dynamic)) ++k;
		if (k < words.size() && keyword(words[k].value)) return false;
		Part p;
		p.last_of_pipeline = last_of_pipeline;
		if (k < words.size()) {
			p.begin = words[k].begin;
			p.text = std::string(trimmed(line.substr(p.begin, at - p.begin)));
			for (size_t i = k; i < words.size(); ++i)
				if (!words[i].redirect) p.argv.push_back(words[i].value);
		} else {
			p.begin = at;
		}
		if (!words.empty()) parts.push_back(std::move(p));
		words.clear();
		return true;
	};
	size_t i = 0;
	while (i < line.size()) {
		const char c = line[i];
		if (c == ' ' || c == '\t') {
			++i;
			continue;
		}
		if (c == '\n' || c == '\r') return false;
		if (c == ';') {
			if (!end_segment(i, true)) return false;
			++i;
			continue;
		}
		if (c == '&' || c == '|') {
			if (i + 1 < line.size() && line[i + 1] == c) { // && ||
				if (words.empty() || !end_segment(i, true)) return false;
				i += 2;
				continue;
			}
			if (c == '&') return false; // a background job, &>
			if (i + 1 < line.size() && line[i + 1] == '&') return false; // |&
			if (words.empty() || !end_segment(i, false)) return false;
			++i;
			continue;
		}
		if (c == '(' || c == ')' || c == '<' || c == '>' || c == '`') return false;
		if (line.substr(i, 4) == "2>&1" && (i + 4 == line.size() || std::strchr(" \t;&|", line[i + 4]))) {
			Word w;
			w.begin = i;
			w.end = i + 4;
			w.value = "2>&1";
			w.redirect = true;
			words.push_back(std::move(w));
			i += 4;
			continue;
		}
		// a word: up to an unquoted blank or operator
		Word w;
		w.begin = i;
		while (i < line.size()) {
			const char d = line[i];
			if (d == ' ' || d == '\t' || d == ';' || d == '&' || d == '|' || d == '\n' || d == '\r') break;
			if (d == '(' || d == ')' || d == '<' || d == '>' || d == '`') return false;
			if (d == '\'') {
				const size_t close = line.find('\'', i + 1);
				if (close == std::string_view::npos) return false;
				w.value.append(line.substr(i + 1, close - i - 1));
				i = close + 1;
				continue;
			}
			if (d == '"') {
				++i;
				bool closed = false;
				while (i < line.size()) {
					const char e = line[i];
					if (e == '"') {
						closed = true;
						++i;
						break;
					}
					if (e == '\\' && i + 1 < line.size() && std::strchr("\"\\$`\n", line[i + 1])) {
						w.value += line[i + 1];
						i += 2;
						continue;
					}
					if (e == '$' || e == '`') w.dynamic = true;
					w.value += e;
					++i;
				}
				if (!closed) return false;
				continue;
			}
			if (d == '\\') {
				if (i + 1 >= line.size() || line[i + 1] == '\n') return false;
				w.value += line[i + 1];
				i += 2;
				continue;
			}
			if (d == '$') {
				if (i + 1 < line.size() && line[i + 1] == '(') return false; // $( ) in a program's place or not: not parsed
				w.dynamic = true;
			}
			if (d == '*' || d == '?' || d == '[' || d == '~' || d == '{') w.dynamic = true;
			w.value += d;
			++i;
		}
		w.end = i;
		words.push_back(std::move(w));
	}
	if (!words.empty() && !end_segment(line.size(), true)) return false;
	// a line that ends with an operator ("git status &&") is not complete
	const std::string_view rest = trimmed(line);
	if (!rest.empty() && (rest.back() == '|' || rest.ends_with("&&"))) return false;
	return true;
}

namespace {
bool condensable(const Part& p) {
	if (p.argv.empty() || !p.last_of_pipeline) return false;
	const std::string& program = p.argv[0];
	if (program.find_first_of("$`*?[{~") != std::string::npos) return false;
	if (builtin(program_name(program))) return false;
	return has_filter(p.argv);
}
} // namespace

std::string rewrite_command(std::string_view line, std::string_view exe) {
	if (line.find("--condense") != std::string_view::npos) return {}; // already
	if (exe.empty() || exe.find_first_of("\"$`\n") != std::string_view::npos) return {};
	std::vector<Part> parts;
	if (!split_command(line, parts)) return {};
	std::string out(line);
	bool changed = false;
	const std::string prefix = "\"" + std::string(exe) + "\" --condense -- ";
	for (auto it = parts.rbegin(); it != parts.rend(); ++it) { // from the end: the offsets before stay valid
		if (!condensable(*it)) continue;
		out.insert(it->begin, prefix);
		changed = true;
	}
	return changed ? out : std::string();
}

Rules parse_rules(const std::vector<std::string>& settings_json) {
	Rules rules;
	for (const std::string& text : settings_json) {
		const auto v = Json::parse(text);
		if (!v || !v->is_object()) continue;
		const Json& permissions = (*v)["permissions"];
		auto take = [&](const char* key, std::vector<std::string>& into) {
			const Json& list = permissions[key];
			if (!list.is_array()) return;
			for (size_t i = 0; i < list.size(); ++i) {
				const std::string rule(trimmed(list[i].as_string()));
				if (rule == "Bash") into.emplace_back();
				else if (rule.starts_with("Bash(") && rule.ends_with(")")) into.push_back(rule.substr(5, rule.size() - 6));
			}
		};
		take("allow", rules.allow);
		take("deny", rules.deny);
		take("ask", rules.ask);
	}
	return rules;
}

namespace {
bool glob(std::string_view pattern, std::string_view text) {
	// '*' any run of characters; everything else itself
	size_t p = 0, t = 0, star = std::string_view::npos, mark = 0;
	while (t < text.size()) {
		if (p < pattern.size() && pattern[p] == '*') {
			star = p++;
			mark = t;
		} else if (p < pattern.size() && pattern[p] == text[t]) {
			++p;
			++t;
		} else if (star != std::string_view::npos) {
			p = star + 1;
			t = ++mark;
		} else {
			return false;
		}
	}
	while (p < pattern.size() && pattern[p] == '*') ++p;
	return p == pattern.size();
}
} // namespace

bool rule_matches(std::string_view pattern, std::string_view command) {
	pattern = trimmed(pattern);
	command = trimmed(command);
	if (pattern.empty() || pattern == "*") return true;
	if (pattern.ends_with(":*")) { // the older prefix form: "git status:*"
		const std::string_view prefix = trimmed(pattern.substr(0, pattern.size() - 2));
		return command == prefix || (command.starts_with(prefix) && command.size() > prefix.size() && (command[prefix.size()] == ' ' || command[prefix.size()] == '\t'));
	}
	if (pattern.find('*') != std::string_view::npos) {
		if (glob(pattern, command)) return true;
		// "ls *" covers a bare "ls" too
		if (pattern.ends_with(" *") && command == trimmed(pattern.substr(0, pattern.size() - 2))) return true;
		return false;
	}
	return command == pattern;
}

bool read_only(const Part& part) {
	if (part.argv.empty()) return true; // NAME=value alone
	const std::string p = program_name(part.argv[0]);
	std::vector<std::string> args(part.argv.begin() + 1, part.argv.end());
	auto has = [&](std::initializer_list<std::string_view> names) {
		for (const std::string& a : args)
			for (std::string_view n : names)
				if (a == n || (a.starts_with(n) && n.starts_with("--") && a.size() > n.size() && a[n.size()] == '=')) return true;
		return false;
	};
	if (one_of(p, { "cd", "pwd", "ls", "tree", "cat", "head", "tail", "wc", "which", "echo", "true", "false", "grep", "egrep", "fgrep" })) return true;
	if (p == "rg") return !has({ "--pre", "--pre-glob" }); // --pre runs a program on each file
	if (p == "find") return !has({ "-exec", "-execdir", "-ok", "-okdir", "-delete", "-fprint", "-fprint0", "-fprintf", "-fls" });
	if (p == "git") {
		size_t i = 0;
		while (i < args.size() && args[i].starts_with("-")) {
			if (args[i] == "-c" || args[i].starts_with("--config-env") || args[i].starts_with("--exec-path")) return false; // configuration runs programs
			if (args[i] == "-C" || args[i] == "--git-dir" || args[i] == "--work-tree") ++i;
			++i;
		}
		if (i >= args.size() || !one_of(args[i], { "status", "diff", "log", "show" })) return false;
		return !has({ "--output", "--ext-diff" });
	}
	return false;
}

std::string hook_output(std::string_view payload, std::string_view exe, bool enabled, const Rules& rules) {
	if (!enabled) return {};
	const auto v = Json::parse(payload);
	if (!v || !v->is_object()) return {};
	// whose hook: Gemini CLI's BeforeTool on run_shell_command; Codex's PreToolUse on Bash (it sends a turn_id);
	// else Claude Code's
	const std::string& tool = (*v)["tool_name"].as_string();
	const bool gemini = (*v)["hook_event_name"].as_string() == "BeforeTool";
	const bool codex = !gemini && v->has("turn_id");
	if (gemini ? tool != "run_shell_command" : tool != "Bash") return {};
	const Json& input = (*v)["tool_input"];
	if (!input.is_object()) return {};
	const std::string& command = input["command"].as_string();
	if (command.empty() || input["run_in_background"].as_bool(false) || input["is_background"].as_bool(false)) return {};
	const std::string mode = (*v)["permission_mode"].as_string();
	if (mode == "plan") return {};
	const std::string rewritten = rewrite_command(command, exe);
	if (rewritten.empty()) return {};
	std::vector<Part> parts;
	if (!split_command(command, parts)) return {};
	if (gemini || codex) {
		// the user's Claude Code rules say nothing about these engines: a command only reads, or Codex in its
		// bypass mode; anything else goes on as the model wrote it and the engine asks as before
		const bool bypass = codex && mode == "bypassPermissions";
		if (!bypass && !std::all_of(parts.begin(), parts.end(), [](const Part& p) { return read_only(p); })) return {};
	} else {
		// a deny or ask rule on any part, or on the whole line: Claude Code decides on the command as it was
		for (const std::vector<std::string>* list : { &rules.deny, &rules.ask })
			for (const std::string& rule : *list) {
				if (rule_matches(rule, command)) return {};
				for (const Part& p : parts)
					if (rule_matches(rule, p.text)) return {};
			}
		if (mode != "bypassPermissions") {
			for (const Part& p : parts) {
				if (read_only(p)) continue;
				const bool allowed = std::any_of(rules.allow.begin(), rules.allow.end(), [&](const std::string& rule) { return rule_matches(rule, p.text); });
				if (!allowed) return {}; // it would ask: it asks about the command as the model wrote it
			}
		}
	}
	Json updated = input;
	updated.set("command", rewritten);
	// Gemini CLI merges hookSpecificOutput.tool_input into the call's arguments and still asks as it would
	if (gemini)
		return Json::object({ { "hookSpecificOutput", Json::object({ { "hookEventName", "BeforeTool" }, { "tool_input", std::move(updated) } }) } }).dump() + "\n";
	return Json::object({ { "hookSpecificOutput", Json::object({ { "hookEventName", "PreToolUse" }, { "permissionDecision", "allow" },
							  { "permissionDecisionReason", "Odin condenses this command's output (the same command and exit code)" },
							  { "updatedInput", std::move(updated) } }) } })
			   .dump() +
		"\n";
}


} // namespace ed::condense
