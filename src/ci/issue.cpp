#include "ci/issue.hpp"

#include "ci/ci_model.hpp"
#include "core/json.hpp"
#include "core/process.hpp"
#include "core/untrusted.hpp"

#include <cctype>
#include <cstdlib>
#include <format>

namespace ed::ci {

long long issue_number(const std::string& text) {
	std::string t = text;
	if (const size_t at = t.find("/issues/"); at != std::string::npos) {
		t = t.substr(at + 8);
		t = t.substr(0, t.find_first_of("/?#"));
	} else if (!t.empty() && t.front() == '#') t.erase(0, 1);
	if (t.empty() || t.size() > 12 || t.find_first_not_of("0123456789") != std::string::npos) return 0;
	return std::atoll(t.c_str());
}

Issue parse_issue(const Json& j) {
	Issue i;
	i.number = j["iid"].is_number() ? j["iid"].as_int() : j["number"].as_int(); // GitLab's "id" is another number
	i.title = j["title"].as_string();
	i.body = j["body"].is_string() ? j["body"].as_string() : j["description"].as_string();
	i.url = j["web_url"].is_string() ? j["web_url"].as_string() : j["url"].as_string();
	return i;
}

std::string issue_branch(const Issue& issue) {
	std::string slug;
	for (const char c : issue.title) {
		const auto u = static_cast<unsigned char>(c);
		if (std::isalnum(u) && u < 128) slug += static_cast<char>(std::tolower(u));
		else if (!slug.empty() && slug.back() != '-') slug += '-';
		if (slug.size() >= 40) break;
	}
	while (!slug.empty() && slug.back() == '-') slug.pop_back();
	return slug.empty() ? std::format("issue-{}", issue.number) : std::format("{}-{}", issue.number, slug);
}

std::string issue_prompt(const Issue& issue) {
	return std::format("Work on the issue #{} ({}).\n{}\nRead the code it is about, say your plan in a few lines, then do it and test it. Do not push.", issue.number, untrusted::line(issue.url),
		untrusted::fence("the issue's title and text", issue.title + "\n\n" + issue.body.substr(0, 12000)));
}

Issue fetch_issue(const std::filesystem::path& repo, const std::string& text, std::string& error) {
	const long long number = issue_number(text);
	if (number <= 0) {
		error = "not an issue's number: " + text;
		return {};
	}
	const ProcessResult remote = Process::run({ "git", "remote", "get-url", "origin" }, repo);
	const Forge forge = remote.exit_code == 0 ? parse_remote(remote.out, {}, {}).forge : Forge::None;
	const std::string n = std::to_string(number);
	const ProcessResult r = forge == Forge::GitLab ? Process::run({ "glab", "api", "projects/:id/issues/" + n }, repo)
												   : Process::run({ "gh", "issue", "view", n, "--json", "number,title,body,url" }, repo);
	const auto j = r.started && r.exit_code == 0 ? Json::parse(r.out) : std::nullopt;
	if (!j || !j->is_object()) {
		error = std::format("the issue {} could not be read: {}", n, !r.started ? std::string(forge == Forge::GitLab ? "glab" : "gh") + " is not installed" : untrusted::line(r.err.empty() ? r.out : r.err));
		return {};
	}
	return parse_issue(*j);
}

} // namespace ed::ci
