// Git worktrees for the branches of a fan-out: each branch works in a worktree of its own made from
// the user's CURRENT state (`git stash create` captures their uncommitted tracked changes as a commit
// without touching their tree, index or stash list), so branches never step on each other nor on
// the user's checkout. The chosen branch's diff (against that base) is applied to the user's folder
// with `git apply` (all or nothing: it refuses rather than overwrite). Blocking (runs git): call off
// the UI thread. Only worktrees under `root_dir` are ever removed.
#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace ed::flow {

namespace fs = std::filesystem;

struct WorktreeResult {
	std::string path;  // the folder to work in (the worktree, or its subfolder matching `cwd`)
	std::string top;   // the worktree's top
	std::string base;  // the commit it starts from
	std::string error;
};
// a worktree of the repository `cwd` is in, at <root_dir>/<name>
WorktreeResult make_worktree(const fs::path& cwd, const fs::path& root_dir, const std::string& name);
// what changed in the worktree since `base` (untracked files included), as a binary patch; files relative to its top
bool diff_worktree(const fs::path& path, const std::string& base, std::string& patch, std::vector<std::string>& files, std::string& error);
// `patch` applied to the repository `cwd` is in (checked first; nothing changes when it does not apply)
bool apply_patch(const fs::path& cwd, const std::string& patch, std::string& error);
// removes a worktree made here (under root_dir) and prunes it; false (and nothing done) for any other folder
// Removal can leave a folder behind while an agent still runs in it (Windows locks a process's
// working directory); it is kept and tried again by every later removal and by this call.
// Returns how many folders are still left.
size_t retry_leftover_worktrees();
bool remove_worktree(const fs::path& cwd, const fs::path& path, const fs::path& root_dir);
// A bot's worktree retired without losing anything (docs/plans/multitasking.md B3e): what it holds that
// differs from its start (committed by the bot or not, new files too) is committed in the worktree itself
// (its own detached HEAD, never a branch of the user's) and kept under the ref `keep_ref`
// ("refs/odin/worktrees/<name>": `git diff <base> <ref>` shows it, `git checkout <ref> -- .` brings it
// back; nothing kept when it holds nothing past `base`, where it started); then `git worktree remove` WITHOUT --force (git refuses a worktree that is still dirty: it is
// kept then, and false with `error`). `kept_ref` gets the ref when one was written ("" nothing to keep).
// Only worktrees under root_dir; never reset, never forced.
bool retire_worktree(const fs::path& cwd, const fs::path& path, const fs::path& root_dir, const std::string& base, const std::string& keep_ref, std::string& kept_ref,
	std::string& error);
// a folder is in a git repository (a worktree for a bot's run can be made from it)
bool in_git_repo(const fs::path& folder);

} // namespace ed::flow
