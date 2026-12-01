// The slim remote server's stand-ins for what the routines service (daemon/) borrows from the
// window and from Pipelines & MRs (docs/remote.md, "Routines on the host"). Compiled into
// custom_editor_server only (EDITOR_HEADLESS), never into the editor:
// - no UI thread: post_ui runs the task at once, timers never fire (core/power keeps a computer
//   awake while a run works: a host does not sleep on its own);
// - no glab / gh reading of its own: pipeline and merge-request triggers come from the editor while
//   it is connected (it forwards what it sees), schedules, docker events, builds and saves run here.
#include "core/raven.hpp"
#include "daemon/ci_fetch.hpp"

namespace ed {

void post_ui(std::function<void()> task) {
	if (task) task();
}

void Timer::start(double, bool, std::function<void()>) {}
void Timer::cancel() {}
bool Timer::active() const { return false; }

namespace ci_fetch {

RepoInfo repo_info(const fs::path&) { return {}; }

std::vector<ci::MergeRequest> mr_snapshot(const fs::path&, const std::string&, size_t, std::string& error) {
	error = "merge requests are read by the editor on this host";
	return {};
}

std::optional<ci::Node> latest_pipeline(const fs::path&, std::string& error) {
	error.clear();
	return std::nullopt;
}

std::string job_log_tail(const fs::path&, long long, long long, size_t, bool& ok) {
	ok = false;
	return "job logs are read by the editor";
}

} // namespace ci_fetch

} // namespace ed
