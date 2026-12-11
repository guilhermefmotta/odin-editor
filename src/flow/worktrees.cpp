#include "flow/worktrees.hpp"

#include "core/files.hpp"
#include "core/process.hpp"

#include <chrono>
#include <format>
#include <mutex>
#include <vector>
#include <thread>

namespace ed::flow {

namespace {

std::string trimmed(std::string s) {
	while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
	return s;
}

ProcessResult git(const fs::path& dir, std::vector<std::string> args, std::string_view input = {}) {
	std::vector<std::string> argv = { "git", "-C", files::generic(dir) };
	argv.insert(argv.end(), args.begin(), args.end());
	return Process::run(argv, dir, input);
}

std::string why(const ProcessResult& r) {
	std::string e = trimmed(r.err.empty() ? r.out : r.err);
	return e.empty() ? std::format("git exited with {}", r.exit_code) : e;
}

bool under(const fs::path& path, const fs::path& root) {
	const std::string p = files::generic(path.lexically_normal()), r = files::generic(root.lexically_normal());
	return !r.empty() && p.size() > r.size() + 1 && p.starts_with(r) && p[r.size()] == '/';
}

} // namespace

WorktreeResult make_worktree(const fs::path& cwd, const fs::path& root_dir, const std::string& name) {
	WorktreeResult out;
	const ProcessResult top = git(cwd, { "rev-parse", "--show-toplevel" });
	if (top.exit_code != 0) {
		out.error = "not a git repository: " + files::generic(cwd);
		return out;
	}
	const fs::path repo = fs::path(trimmed(top.out));
	// the user's current state as a commit (their uncommitted tracked changes), else HEAD
	std::string base = trimmed(git(repo, { "stash", "create", "odin fan-out base" }).out);
	if (base.empty()) {
		const ProcessResult head = git(repo, { "rev-parse", "--verify", "-q", "HEAD" });
		if (head.exit_code != 0) {
			out.error = "the repository has no commit yet";
			return out;
		}
		base = trimmed(head.out);
	}
	std::string safe;
	for (char c : name) safe += std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' ? c : '-';
	const fs::path path = root_dir / safe;
	std::error_code ec;
	fs::create_directories(root_dir, ec);
	if (fs::exists(path, ec)) {
		out.error = "already exists: " + files::generic(path);
		return out;
	}
	const ProcessResult add = git(repo, { "worktree", "add", "--detach", files::generic(path), base });
	if (add.exit_code != 0) {
		out.error = why(add);
		return out;
	}
	out.top = files::generic(path);
	out.base = base;
	// the same subfolder as the caller's (a project of a monorepo)
	const fs::path rel = fs::path(files::generic(cwd)).lexically_relative(fs::path(files::generic(repo)));
	out.path = rel.empty() || rel == "." || rel.string().starts_with("..") ? out.top : files::generic(path / rel);
	return out;
}

bool diff_worktree(const fs::path& path, const std::string& base, std::string& patch, std::vector<std::string>& files_out, std::string& error) {
	const ProcessResult top = git(path, { "rev-parse", "--show-toplevel" });
	if (top.exit_code != 0) {
		error = "not a worktree: " + files::generic(path);
		return false;
	}
	const fs::path wt(trimmed(top.out));
	// new files count (the worktree's own index: nothing of the user's)
	const ProcessResult add = git(wt, { "add", "-A" });
	if (add.exit_code != 0) {
		error = why(add);
		return false;
	}
	const ProcessResult diff = git(wt, { "diff", "--cached", "--binary", "--no-color", base });
	if (diff.exit_code != 0) {
		error = why(diff);
		return false;
	}
	patch = diff.out;
	const ProcessResult names = git(wt, { "diff", "--cached", "--name-only", "--no-color", base });
	files_out.clear();
	size_t at = 0;
	while (at < names.out.size()) {
		const size_t nl = names.out.find('\n', at);
		std::string line = names.out.substr(at, nl == std::string::npos ? std::string::npos : nl - at);
		if (!line.empty() && line.back() == '\r') line.pop_back();
		if (!line.empty()) files_out.push_back(line);
		if (nl == std::string::npos) break;
		at = nl + 1;
	}
	return true;
}

bool apply_patch(const fs::path& cwd, const std::string& patch, std::string& error) {
	if (patch.empty()) return true;
	const ProcessResult top = git(cwd, { "rev-parse", "--show-toplevel" });
	if (top.exit_code != 0) {
		error = "not a git repository: " + files::generic(cwd);
		return false;
	}
	const fs::path repo(trimmed(top.out));
	const ProcessResult check = git(repo, { "apply", "--check", "--binary", "-" }, patch);
	if (check.exit_code != 0) {
		error = why(check);
		return false;
	}
	const ProcessResult apply = git(repo, { "apply", "--binary", "-" }, patch);
	if (apply.exit_code != 0) {
		error = why(apply);
		return false;
	}
	return true;
}

namespace {
// folders git could not delete yet (Windows: a live agent still has its working directory there);
// every later removal tries them again
std::mutex g_leftovers_mutex;
std::vector<fs::path> g_leftovers;

bool delete_folder(const fs::path& path) {
	std::error_code ec;
	for (int attempt = 0; attempt < 5 && fs::exists(path, ec); ++attempt) {
		if (attempt > 0) std::this_thread::sleep_for(std::chrono::milliseconds(100));
		ec.clear();
		fs::remove_all(path, ec);
	}
	return !fs::exists(path, ec);
}
} // namespace

size_t retry_leftover_worktrees() {
	std::vector<fs::path> list;
	{
		std::lock_guard lock(g_leftovers_mutex);
		list.swap(g_leftovers);
	}
	std::vector<fs::path> still;
	for (const fs::path& p : list) {
		if (!delete_folder(p)) still.push_back(p);
	}
	std::lock_guard lock(g_leftovers_mutex);
	g_leftovers.insert(g_leftovers.end(), still.begin(), still.end());
	return g_leftovers.size();
}

bool remove_worktree(const fs::path& cwd, const fs::path& path, const fs::path& root_dir) {
	if (!under(path, root_dir)) return false;
	retry_leftover_worktrees();
	const ProcessResult top = git(cwd, { "rev-parse", "--show-toplevel" });
	const fs::path repo = top.exit_code == 0 ? fs::path(trimmed(top.out)) : cwd;
	git(repo, { "worktree", "remove", "--force", files::generic(path) });
	if (!delete_folder(path)) {
		std::lock_guard lock(g_leftovers_mutex);
		g_leftovers.push_back(path);
	}
	git(repo, { "worktree", "prune" });
	return true;
}

} // namespace ed::flow
