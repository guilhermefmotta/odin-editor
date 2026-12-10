// The glab / gh plumbing of ci/ci_center.cpp shared with the New Merge Request sheet
// (ci/mr_sheet.cpp). Worker threads only: each call runs a process and waits for it.
#pragma once

#include "ci/ci_center.hpp"
#include "core/process.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ed::ci {

// glab / gh with `args` in the repository (glab api: --hostname of its remote); `input` on stdin
ProcessResult forge_run(const CiCenter::Repo& repo, std::vector<std::string> args, std::string_view input = {});
// what failed, readable (not installed, not logged in, the CLI's message)
std::string forge_error(const ProcessResult& r, const CiCenter::Repo& repo);
// gh's "-R owner/repo" (host/owner/repo off github.com)
std::vector<std::string> gh_repo_args(const CiCenter::Repo& repo);
// the repository of a folder (the folder or the nearest one above with .git), its forge
std::optional<CiCenter::Repo> repo_at(const fs::path& dir);
// the hosts of glab's (GitLab) / gh's (GitHub) configuration on this machine, GITLAB_HOST too
std::vector<std::string> forge_hosts(Forge forge);

} // namespace ed::ci
