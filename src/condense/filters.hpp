// The condenser's filters (condense.hpp) and the line helpers they share. Internal to src/condense.
#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace ed::condense::detail {

using Lines = std::vector<std::string>;

// what a filter is given: the command (argv[0] already a program name), its output's lines (clean()ed,
// no line ends) and its exit code
struct Input {
	std::vector<std::string> argv; // argv[0]: program_name()
	std::vector<std::string> args; // the arguments after the sub-command ("git -C x diff --stat" -> --stat)
	std::string sub;               // the sub-command ("diff"; "" none)
	int exit_code = 0;
};

// ---- helpers ----
bool starts_with(std::string_view s, std::string_view p);
bool contains(std::string_view s, std::string_view p);
bool icontains(std::string_view s, std::string_view p); // ASCII case-insensitive
std::string_view trim(std::string_view s);
std::string_view trim_left(std::string_view s);
bool has_arg(const std::vector<std::string>& args, std::initializer_list<std::string_view> names); // exact or name=...
// an error, a failure, a warning, a panic... (a line no filter may drop)
bool important(std::string_view line);
// "path/file.ext:12" somewhere in the line
bool has_file_line(std::string_view line);
// "... N more <what>" when more than `max` lines: the first `max` kept
void cap(Lines& lines, size_t max, std::string_view what);
// long lines cut at `max` bytes (UTF-8 safe), the rest counted
void cut_long(Lines& lines, size_t max);
// runs of blank lines become one; none at the start or end
void squeeze_blank(Lines& lines);
// the same line several times in a row: once, with "(xN)"
void collapse_repeats(Lines& lines);
// runs of 3 spaces or more become 2 (tables: docker ps, kubectl get)
void squeeze_spaces(Lines& lines);

// ---- the filters (one per family) ----
Lines git_status(const Input& in, Lines lines);
Lines git_diff(const Input& in, Lines lines);
Lines git_show(const Input& in, Lines lines);
Lines git_log(const Input& in, Lines lines);
Lines cargo(const Input& in, Lines lines);
Lines go(const Input& in, Lines lines);
Lines js_install(const Input& in, Lines lines);
Lines js_script(const Input& in, Lines lines); // npm test / run build: the script's output, sniffed
Lines js_test(const Input& in, Lines lines);   // jest, vitest
Lines pytest(const Input& in, Lines lines);
Lines build(const Input& in, Lines lines); // make, cmake, ninja
Lines ctest(const Input& in, Lines lines);
Lines ls(const Input& in, Lines lines);
Lines find(const Input& in, Lines lines);
Lines tree(const Input& in, Lines lines);
Lines grep(const Input& in, Lines lines);
Lines docker(const Input& in, Lines lines);
Lines kubectl(const Input& in, Lines lines);
// a long log (docker / kubectl logs): errors and warnings of the head, then the tail
Lines logs(const Input& in, Lines lines);

} // namespace ed::condense::detail
