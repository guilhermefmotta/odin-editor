// What the background service (daemon/) reads from GitLab / GitHub without a window: blocking
// calls of glab / gh, for a worker thread. The editor's Pipelines & MRs (ci/ci_center) does the
// same through its own queue; these share its code (defined at the end of ci/ci_center.cpp).
#pragma once

#include "ci/ci_model.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace ed::ci_fetch {

namespace fs = std::filesystem;

// the repository of `dir` as the CLIs see it (empty name when it is not one glab / gh knows)
struct RepoInfo {
	std::string dir, name, branch;
	bool forge = false; // GitLab or GitHub
};
RepoInfo repo_info(const fs::path& dir);

// merge requests ("mine", "review", "repo"); the first `detail` with their threads
std::vector<ci::MergeRequest> mr_snapshot(const fs::path& dir, const std::string& scope, size_t detail, std::string& error);

// the newest pipeline of the current branch of `dir`, with its jobs when it ended in failure
// (nullopt with `error` when it cannot be read; nullopt and no error when there is none)
std::optional<ci::Node> latest_pipeline(const fs::path& dir, std::string& error);

// the last `lines` lines of a job's log (cleaned); ok false: the text says why
std::string job_log_tail(const fs::path& dir, long long job, long long project, size_t lines, bool& ok);

} // namespace ed::ci_fetch
