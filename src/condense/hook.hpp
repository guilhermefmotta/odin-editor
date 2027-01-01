// Claude Code's PreToolUse hook on Bash (Odin's plugin, panels/claude_integration): a command whose program
// has a condenser filter is rewritten to `"<odin-editor>" --condense -- <command>`, so its output reaches the
// model condensed (condense.hpp). On while [ai] condense is (the default), off for a session turned off from
// the composer (engines.hpp) or with ODIN_CONDENSE=0 in its environment. The same hook serves Codex's
// PreToolUse (a payload with a turn_id) and Gemini CLI's BeforeTool on run_shell_command (engines.hpp
// installs it there): for those only commands that only read are rewritten (Codex in bypass mode: any),
// and Gemini gets its own output (hookSpecificOutput.tool_input, no decision: it asks as it would).
//
// Never rewritten: builtins and keywords (cd, export, source, if, for...), commands with a redirection,
// a heredoc, a subshell, a background job or several lines; in a pipeline only its last program is (what
// the others print goes to the next one, not to the model); in a && / || / ; chain, each program with a
// filter. A command that runs in the background (run_in_background) is left as it is: its output would
// only come when it ends.
//
// Permissions: Claude Code checks its rules against the command the hook returns, so a rewritten command
// would no longer match the user's "Bash(git status:*)". The hook therefore rewrites only a command it may
// approve itself: no deny / ask rule matches any part of it, and in bypass mode, or when every part is
// allowed by an allow rule or only reads (git status / diff / log / show, ls, find, tree, grep, rg, cd,
// pwd...). Any other command is left as it is, and Claude Code asks as before.
#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace ed::condense {

namespace fs = std::filesystem;

// a simple command of a shell line: where it is and its words (quotes removed)
struct Part {
	size_t begin = 0;              // the offset of its program in the line (after NAME=value assignments)
	std::string text;              // the command from its program on, as written
	std::vector<std::string> argv; // the words from the program on (redirections such as 2>&1 left out)
	bool last_of_pipeline = true;  // false: its output goes to the next program of a pipeline
};

// the simple commands of `line`; false when it uses what is not parsed here (a redirection to a file, a
// heredoc, $( ) or backticks in a program's place, a subshell, &, a keyword, a newline)
bool split_command(std::string_view line, std::vector<Part>& parts);

// the line with each part that has a filter prefixed by `"<exe>" --condense -- `; "" when nothing changes
std::string rewrite_command(std::string_view line, std::string_view exe);

// the user's Bash rules: "git status:*", "npm run test", "ls *" ("" : the whole tool)
struct Rules {
	std::vector<std::string> allow, deny, ask;
};
// Bash(...) rules of settings.json texts, in order (the user's, the project's, the local, the managed one)
Rules parse_rules(const std::vector<std::string>& settings_json);
// `command` (a part's text) matches a rule's pattern ("" : every command)
bool rule_matches(std::string_view pattern, std::string_view command);
// a part that only reads (it may be approved without a rule)
bool read_only(const Part& part);

// what the hook prints for its payload (Claude Code's PreToolUse JSON): the rewritten input, approved,
// or "" (nothing: the call goes on as it was)
std::string hook_output(std::string_view payload, std::string_view exe, bool enabled, const Rules& rules);

// (the hook's command in hooks.json: panels::condense_hook_command)
// `odin-editor --condense-hook`: reads the payload on stdin, prints the decision. Always exits 0.
int run_hook();

} // namespace ed::condense
