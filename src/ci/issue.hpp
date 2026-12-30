// An issue of the repository's GitHub / GitLab (through gh / glab), as the start of a piece of work: the branch it
// names and the text the bot gets. Its words are other people's: marked as data (core/untrusted).
#pragma once

#include <filesystem>
#include <string>

namespace ed {
class Json;
}

namespace ed::ci {

struct Issue {
	long long number = 0;
	std::string title, body, url;
};
// "12", "#12" or the issue's address; 0: none of these
long long issue_number(const std::string& text);
Issue parse_issue(const Json& answer); // gh issue view --json number,title,body,url, or GitLab's own
std::string issue_branch(const Issue& issue); // "12-check-the-empty-password"
std::string issue_prompt(const Issue& issue);
// blocking (runs git and gh / glab)
Issue fetch_issue(const std::filesystem::path& repo, const std::string& text, std::string& error);

} // namespace ed::ci
