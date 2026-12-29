#include "flow/worktrees.hpp"

#include "core/files.hpp"
#include "core/process.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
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
	// the user's untracked files (git's own list: the ignored ones are not in it) copied in (only read
	// on the user's side) and committed in the worktree's detached HEAD: that is where the bot starts
	const ProcessResult others = git(repo, { "ls-files", "--others", "--exclude-standard", "-z" });
	size_t copied = 0;
	if (others.exit_code == 0) {
		size_t at = 0;
		while (at < others.out.size()) {
			const size_t end = std::min(others.out.find('\0', at), others.out.size());
			const std::string rel = others.out.substr(at, end - at);
			at = end + 1;
			if (rel.empty() || rel.back() == '/') continue; // a repository of its own inside: not copied
			const fs::path from = repo / fs::path(rel), to = path / fs::path(rel);
			std::error_code e;
			const fs::file_status st = fs::symlink_status(from, e);
			if (e) continue;
			fs::create_directories(to.parent_path(), e);
			e.clear();
			if (fs::is_symlink(st)) fs::copy_symlink(from, to, e);
			else if (fs::is_regular_file(st)) fs::copy_file(from, to, fs::copy_options::overwrite_existing, e);
			else continue;
			if (!e) ++copied;
		}
	}
	if (copied > 0 && git(path, { "add", "-A" }).exit_code == 0) {
		const ProcessResult commit = git(path, { "-c", "user.name=Odin", "-c", "user.email=odin@localhost", "-c", "commit.gpgsign=false", "commit",
			"--no-verify", "-q", "-m", "odin: the folder as the user had it (untracked files included)" });
		const std::string head = trimmed(git(path, { "rev-parse", "HEAD" }).out);
		if (commit.exit_code == 0 && !head.empty()) base = head;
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

bool retire_worktree(const fs::path& cwd, const fs::path& path, const fs::path& root_dir, const std::string& base, const std::string& keep_ref, std::string& kept_ref,
	std::string& error) {
	kept_ref.clear();
	std::error_code canon;
	// the same folder however it is spelled (/tmp is /private/tmp on macOS: git answers with the real path)
	const fs::path real_path = fs::weakly_canonical(path, canon), real_root = fs::weakly_canonical(root_dir, canon);
	if (!under(path, root_dir) && !under(real_path, real_root)) {
		error = "not a worktree Odin made: " + files::generic(path);
		return false;
	}
	std::error_code ec;
	const ProcessResult top = git(cwd, { "rev-parse", "--show-toplevel" });
	const fs::path repo = top.exit_code == 0 ? fs::path(trimmed(top.out)) : cwd;
	if (!fs::exists(path, ec)) {
		git(repo, { "worktree", "prune" });
		return true;
	}
	// everything it holds, committed in its own detached HEAD (nothing of the user's index or branches)
	if (git(path, { "add", "-A" }).exit_code != 0) {
		error = "could not read the worktree's changes: kept at " + files::generic(path);
		return false;
	}
	if (git(path, { "diff", "--cached", "--quiet" }).exit_code != 0) {
		const ProcessResult commit = git(path, { "-c", "user.name=Odin", "-c", "user.email=odin@localhost", "-c", "commit.gpgsign=false", "commit",
			"--no-verify", "-q", "-m", "odin: a bot's worktree, kept when it was removed" });
		if (commit.exit_code != 0) {
			error = "could not keep the worktree's changes (" + why(commit) + "): kept at " + files::generic(path);
			return false;
		}
	}
	// its HEAD kept under the ref when it moved from where the worktree started (the bot's work, committed)
	const std::string head = trimmed(git(path, { "rev-parse", "HEAD" }).out);
	const std::string start = base.empty() ? std::string() : trimmed(git(path, { "rev-parse", "--verify", "-q", base + "^{commit}" }).out);
	if (!head.empty() && head != start && !keep_ref.empty()) {
		if (git(repo, { "update-ref", keep_ref, head }).exit_code != 0) {
			error = "could not keep the worktree's changes under " + keep_ref + ": kept at " + files::generic(path);
			return false;
		}
		kept_ref = keep_ref;
	}
	// no --force: git refuses a worktree that is still dirty (it is kept then)
	const ProcessResult rm = git(repo, { "worktree", "remove", files::generic(path) });
	if (rm.exit_code != 0) {
		error = why(rm) + " (kept at " + files::generic(path) + ")";
		return false;
	}
	git(repo, { "worktree", "prune" });
	return true;
}

std::vector<KeptRefInfo> kept_refs(const fs::path& cwd) {
	std::vector<KeptRefInfo> out;
	const ProcessResult top = git(cwd, { "rev-parse", "--show-toplevel" });
	if (top.exit_code != 0) return out;
	const ProcessResult list = git(fs::path(trimmed(top.out)), { "for-each-ref", "--format=%(refname) %(committerdate:unix)", "refs/odin/worktrees/" });
	size_t at = 0;
	while (at < list.out.size()) {
		const size_t nl = std::min(list.out.find('\n', at), list.out.size());
		std::string line = list.out.substr(at, nl - at);
		at = nl + 1;
		if (!line.empty() && line.back() == '\r') line.pop_back();
		const size_t sp = line.rfind(' ');
		if (sp == std::string::npos || !line.starts_with("refs/odin/worktrees/")) continue;
		out.push_back({ line.substr(0, sp), std::atoll(line.c_str() + sp + 1) });
	}
	return out;
}

size_t delete_kept_refs(const fs::path& cwd, const std::vector<std::string>& refs) {
	const ProcessResult top = git(cwd, { "rev-parse", "--show-toplevel" });
	if (top.exit_code != 0) return 0;
	const fs::path repo(trimmed(top.out));
	size_t n = 0;
	for (const std::string& r : refs)
		if (r.starts_with("refs/odin/worktrees/") && r.size() > 20 && git(repo, { "update-ref", "-d", r }).exit_code == 0) ++n;
	return n;
}

bool drop_applied_ref(const fs::path& cwd, const std::string& base, const std::string& ref, const std::string& applied) {
	if (base.empty() || !ref.starts_with("refs/odin/worktrees/")) return false;
	const ProcessResult top = git(cwd, { "rev-parse", "--show-toplevel" });
	if (top.exit_code != 0) return false;
	const fs::path repo(trimmed(top.out));
	const ProcessResult diff = git(repo, { "diff", "--binary", "--no-color", base, ref });
	if (diff.exit_code != 0 || diff.out != applied) return false; // it holds more than was applied: kept
	return git(repo, { "update-ref", "-d", ref }).exit_code == 0;
}

bool in_git_repo(const fs::path& folder) {
	std::error_code ec;
	for (fs::path p = folder; !p.empty(); p = p.parent_path()) {
		if (fs::exists(p / ".git", ec)) return true;
		if (p == p.parent_path()) break;
	}
	return false;
}

} // namespace ed::flow
