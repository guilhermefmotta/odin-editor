// The search scope of a workspace: which of its folders quick open, search in files, symbol
// search, "@file" mentions and the explorer's filter look in (docs/features.md, "Search scope").
//
// A list of rules on index paths (as Workspace::entries() shows them: "svc-a", "api/src", ""
// the whole workspace), each including or excluding a folder and everything under it. A path
// takes the rule of its nearest folder that has one; no rule: in scope. So "only these" is
// "exclude everything ("") and include these", and a folder included inside an excluded one
// is in scope while its siblings are not.
//
// The scan of the index never walks a folder that is out of scope and holds no included
// folder (walk()): with 3 repositories of 90 in scope, the 87 others are not read at all. Their
// rows stay in the tree (dimmed, "excluded") so they can be included again.
//
// Kept per workspace in <config>/scope/<hash of the workspace's key>.json. Pure: no UI, tested.
#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ed {

class Json;
namespace fs = std::filesystem;

namespace scope {

struct Rule {
	std::string path; // index path, '/' separators, no trailing one; "" the whole workspace
	bool include = true;
	bool operator==(const Rule&) const = default;
};

// a folder's checkbox in the explorer
enum class State { In, Out, Partial };

class SearchScope {
public:
	// no rule: everything in scope
	bool active() const { return !rules_.empty(); }
	const std::vector<Rule>& rules() const { return rules_; }
	void set_rules(std::vector<Rule> rules);

	// `path` (a file or a folder) is searched
	bool in_scope(std::string_view path) const;
	// a folder the scan descends: in scope, or holding an included folder
	bool walk(std::string_view dir) const;
	// an include rule strictly below `dir`
	bool has_included_below(std::string_view dir) const;
	// an exclude rule strictly below `dir`
	bool has_excluded_below(std::string_view dir) const;
	// In: it and everything under it; Out: nothing under it; Partial: some of it
	State state(std::string_view dir) const;
	// "only these": everything else excluded
	bool only_mode() const;

	// the operations (the explorer's menu, the MCP tool): each folder and what is under it
	void include(const std::vector<std::string>& paths);
	void exclude(const std::vector<std::string>& paths);
	void only(const std::vector<std::string>& paths);
	void reset() { rules_.clear(); }
	// Space on a selection: every one out when all are in, else every one in
	void toggle(const std::vector<std::string>& paths);

	// "Scope: 3 folders", "Scope: 5 folders excluded"; "" when everything is searched
	std::string chip_text() const;
	// how many of `folders` (the top folders of the tree) are in scope, wholly or partly
	size_t count_in(const std::vector<std::string>& folders) const;

	std::string to_json() const;
	static std::optional<SearchScope> from_json(std::string_view text);
	bool operator==(const SearchScope&) const = default;

private:
	const Rule* nearest(std::string_view path) const;
	void drop_at_or_below(std::string_view path);
	std::vector<Rule> rules_;
};

// "./a/b/" -> "a/b"; "\" -> "/"
std::string normalize(std::string_view path);
// `path` is `dir` or inside it ("" holds everything)
bool is_under(std::string_view path, std::string_view dir);
// lower case, the accents of Latin letters taken off ("Apuração" -> "apuracao")
std::string fold(std::string_view text);
// '*' (any run, '/' included), '?' (one character), case and accents ignored
bool glob_match(std::string_view pattern, std::string_view text);

// The folders `pattern` names among `folders` (index paths): an exact path; a glob ("*-api",
// "svc/*") on the leaf name, or on the whole path when it has a '/'; else the folders whose name
// (or path, with a '/') holds it, accents and case ignored ("apuracao" matches "apuracao-api",
// "Apuração"). Only the outermost of nested matches. Sorted.
std::vector<std::string> match_folders(const std::vector<std::string>& folders, std::string_view pattern);

// <config>/scope/<hash of the key>.json
fs::path file_for(const fs::path& config_dir, const std::string& workspace_key);
bool save(const fs::path& file, const SearchScope& scope);
SearchScope load(const fs::path& file); // empty when missing or unreadable

// A WORKSPACES workspace keeps its own scope, by its id (two workspaces on one folder each have
// theirs): the key "odin-workspace:<id>". Its file is written even when everything is searched (it
// tells the scope was moved to the id). Before, scopes were kept by the folder (`legacy_key`, the
// workspace's folder or .ced-workspace file): read once from there when the id has none yet (the
// folder's file stays: another workspace on that folder takes it the same way).
std::string workspace_key(std::string_view id);
SearchScope load_workspace(const fs::path& config_dir, std::string_view id, const std::string& legacy_key);
bool save_workspace(const fs::path& config_dir, std::string_view id, const SearchScope& scope);
// a workspace closed: its scope file goes
void forget_workspace(const fs::path& config_dir, std::string_view id);

// PLACES' choice (<config>/place-scope.json, {"<owner>": "<folder>"}) of a workspace is kept by its id:
// owner "workspace-id:<id>"; it was kept by the folder ("workspace:<folder>", `legacy`). The id's
// entry, else (the first time) the legacy one copied to it. True when `all` changed (to write back).
std::string place_owner(std::string_view id);
bool migrate_place(Json& all, const std::string& owner, const std::string& legacy);

// The folders a selection in the tree acts on: its folders, each once, the ones inside
// another of them dropped (the outer one covers them). Sorted.
std::vector<std::string> selection_targets(std::vector<std::string> folders);

} // namespace scope
} // namespace ed
