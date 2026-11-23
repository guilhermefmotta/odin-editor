// Small in-place edits of an editor.toml, keeping what the user wrote: comments,
// blank lines, key order and keys the editor does not know. Only the values the
// Settings modal changes are rewritten; a missing key goes to the end of its
// section, a missing section to the end of the file.
#pragma once

#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace ed::toml_edit {

// A TOML value written out: "\"text\"", "4", "true", "[\"a\", \"b\"]"
std::string quote(std::string_view text);
std::string boolean(bool value);
std::string number(double value); // 14 or 14.5
std::string string_array(const std::vector<std::string>& items);

// sets section.key = literal ("" section: before the first table). A trailing
// "# comment" on the replaced line is kept.
std::string set(std::string text, std::string_view section, std::string_view key, std::string_view literal);

// replaces every [[name]] block by the given ones (each block: "key = literal" lines),
// written where the first one was (or at the end)
std::string set_table_array(std::string text, std::string_view name, const std::vector<std::string>& blocks);

// "section.key" for every key the text sets ("key" for top-level ones); tables of arrays are skipped
std::set<std::string> keys(std::string_view text);

} // namespace ed::toml_edit
