// "New Merge Request": the pure side of the sheet (ci/mr_sheet.cpp). The title from the branch /
// the first commit (a ticket prefix like ISSUE-1234 kept), the repository's MR templates, the
// target branch chosen by default, the glab / gh arguments that create it, and what the forge
// answers (people, labels, milestones, the created MR's link). No window, no process.
#pragma once

#include "ci/ci_model.hpp"
#include "core/json.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ed::ci {

namespace fs = std::filesystem;

struct NewMr {
	std::string source, target, title, description;
	bool draft = false;
	bool remove_source = true; // GitLab: delete the source branch after the merge
	bool squash = false;       // GitLab: squash the commits when merging
	std::vector<std::string> reviewers, assignees, labels; // logins / label names
	std::string milestone;                                 // its title ("" none)
};

// "ISSUE-1234" in "feature/ISSUE-1234-login" / "ISSUE-1234: fix it" ("" none): letters (an upper
// case first), digits allowed after, a dash, digits
std::string ticket_of(std::string_view text);
// "feature/ISSUE-1234-add-login" -> "ISSUE-1234 Add login"; "fix/null_pointer" -> "Null pointer"
std::string title_from_branch(std::string_view branch);
// the title shown first: the first commit's subject (its ticket put in front when the branch has
// one and the subject does not), else the branch made readable
std::string default_title(std::string_view branch, std::string_view first_subject);

// --- templates ---
struct MrTemplate {
	std::string name; // "Default", "Bug fix", "pull_request_template"
	fs::path path;
	bool preferred = false; // GitLab's Default.md, GitHub's single template
};
// GitLab: .gitlab/merge_request_templates/*.md; GitHub: .github/pull_request_template.md,
// pull_request_template.md, docs/pull_request_template.md and the PULL_REQUEST_TEMPLATE/
// folders (any case). Sorted by name, the preferred one first
std::vector<MrTemplate> find_templates(const fs::path& repo, Forge forge);
// "Bug_fix.md" -> "Bug fix"
std::string template_name(const fs::path& file);
// the section headings ("## What", "## Why"...) of a template, without the hashes
std::vector<std::string> template_sections(std::string_view body);
// a template's text without its HTML comments (<!-- hints -->), blank runs folded
std::string template_body(std::string_view text);

// --- the target ---
struct BaseCandidate {
	std::string name;
	int ahead = -1; // commits of the source not in it (rev-list --count base..source); -1 unknown
};
// the target shown first: the closest base (the fewest commits ahead), the default branch on a
// tie or when nothing is known, never the source itself; "main" when there is nothing at all
std::string choose_target(std::string_view default_branch, const std::vector<BaseCandidate>& candidates, std::string_view source);
// the branches a picker offers: locals and the remotes' (origin/x -> x), no HEAD, unique, sorted;
// lines of `git for-each-ref --format=%(refname:short) refs/heads refs/remotes`
std::vector<std::string> branch_names(std::string_view for_each_ref);

// --- creating it ---
// glab mr create (with --yes --no-editor: nothing asked). The description travels as one
// argument (no shell: posix_spawn / CreateProcess quote it as it is)
std::vector<std::string> glab_create_args(const NewMr& mr, bool no_editor = true);
// glab api POST projects/:id/merge_requests: the description read from a file (-F description=@path),
// for a description too long for a command line or a glab started through cmd.exe (a .cmd shim)
std::vector<std::string> glab_api_create_args(const NewMr& mr, std::string_view project_encoded, const std::string& description_file,
	const std::vector<long long>& reviewer_ids = {}, const std::vector<long long>& assignee_ids = {});
// whether glab mr create can carry the description: not when glab is a .cmd / .bat (cmd.exe would
// split it at its newlines) or the text is too long for a command line
bool glab_inline_ok(std::string_view description, std::string_view glab_path);
// gh pr create, the body from a file (--body-file); repo: "-R owner/repo" arguments
std::vector<std::string> gh_create_args(const NewMr& mr, const std::string& body_file, const std::vector<std::string>& repo = {});
// glab's "unknown flag: --no-editor" (an older glab): retried without it
bool unknown_flag(std::string_view error, std::string_view flag);

struct Created {
	std::string url;
	long long iid = 0;
};
// the link glab / gh print once it is created (the last http(s) URL of the output), its number
Created created_of(std::string_view output);

// --- what the forge answers ---
struct Person {
	std::string login, name, avatar;
	long long id = 0;
};
// GitLab projects/:id/members/all, users?search=; GitHub repos/:o/:r/collaborators (array)
std::vector<Person> people_of(const Json& list);
// "Alice Smith" -> "AS", "bob" -> "BO"
std::string initials(std::string_view name_or_login);
// the ones matching `query` (login or name, any case), the start of a word first; at most `max`
std::vector<Person> filter_people(const std::vector<Person>& all, std::string_view query, size_t max = 30);
// GitLab projects/:id/labels; gh label list --json name,color
std::vector<std::string> labels_of(const Json& list);
// GitLab projects/:id/milestones?state=active (title); GitHub repos/:o/:r/milestones (title)
std::vector<std::string> milestones_of(const Json& list);
// the open MR / PR of a branch, if any: GitLab merge_requests?source_branch= (array), gh pr list --json
std::optional<MergeRequest> existing_mr(const Json& list, Forge forge);

// --- the AI draft ---
// a short prompt for claude -p (haiku): the commits, the diff stat, the template's sections
std::string ai_prompt(std::string_view branch, std::string_view target, std::string_view commits, std::string_view diffstat, std::string_view template_text);
// "TITLE: ...\n\n<description>" (a ``` fence around it taken off): the title and the description
std::pair<std::string, std::string> parse_ai_reply(std::string_view reply);

} // namespace ed::ci
