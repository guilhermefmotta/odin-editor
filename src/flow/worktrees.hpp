// Git worktrees for the branches of a fan-out: each branch works in a worktree of its own made from
// the user's CURRENT state (`git stash create` captures their uncommitted tracked changes as a commit
// without touching their tree, index or stash list), so branches never step on each other nor on
// the user's checkout. The chosen branch's diff (against that base) is applied to the user's folder
// with `git apply` (all or nothing: it refuses rather than overwrite). Blocking (runs git): call off
// the UI thread. Only worktrees under `root_dir` are ever removed, and never with --force: what one holds that is
// nowhere else is kept first (retire_worktree). Several bots work on one repository: a command that finds git's
// lock held is run again for about 3 s.
//
// `.worktreeinclude` (at the repository's top, gitignore patterns): files git ignores that a new worktree gets
// too, an .env a build needs. Only files that are ignored and inside the repository's folder, no link leading out of
// it, up to 64 MB / 2000 files. They are never in a patch nor under a kept ref, whatever the bot does to
// .gitignore; one the bot changed keeps the worktree from being removed (at_risk_files).
#pragma once

#include <cstddef>
#include <cstdint>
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
	std::string note;  // what .worktreeinclude asked for and was not copied ("" nothing)
};
// a worktree of the repository `cwd` is in, at <root_dir>/<name>. It starts from the user's folder as
// it is: their uncommitted tracked changes (git stash create) and their untracked files (not the
// ignored ones), copied in and committed in the worktree's own detached HEAD (its base). The user's
// folder, index, branches and stash list are only read.
WorktreeResult make_worktree(const fs::path& cwd, const fs::path& root_dir, const std::string& name);
// What the user set up for every new worktree of a repository, kept in the repository's own git config on this
// computer (`git config odin.worktreeSetup "npm ci"`, `git config --add odin.worktreeLink node_modules`): a clone
// never brings it, so a repository cannot make Odin run anything.
struct WorktreeSetup {
	std::string command;            // run once in the new worktree, through the shell ("" none)
	std::vector<std::string> links; // folders git ignores that the worktree shares with the checkout by a link
};
WorktreeSetup worktree_setup(const fs::path& cwd);
bool set_worktree_setup(const fs::path& cwd, const WorktreeSetup& setup, std::string& error);
// A worktree of the user's own on a named branch, beside the checkout (<repo>-worktrees/<branch>). `name`: a new
// branch (from `from`, "" the remote's default branch), one that exists here or on origin, or a request: "#12"
// (GitHub), "!12" (GitLab). Never removed by Odin.
WorktreeResult make_branch_worktree(const fs::path& cwd, const std::string& name, const std::string& from);
// what changed in the worktree since `base` (untracked files included), as a binary patch; files relative to its top
bool diff_worktree(const fs::path& path, const std::string& base, std::string& patch, std::vector<std::string>& files, std::string& error);
// `patch` applied to the repository `cwd` is in (checked first; nothing changes when it does not apply)
bool apply_patch(const fs::path& cwd, const std::string& patch, std::string& error);
// A bot's worktree retired without losing anything (docs/plans/multitasking.md B3e): what it holds that
// differs from its start (committed by the bot or not, new files too) is committed in the worktree itself
// (its own detached HEAD, never a branch of the user's) and kept under the ref `keep_ref`
// ("refs/odin/worktrees/<name>": `git diff <base> <ref>` shows it, `git checkout <ref> -- .` brings it
// back; nothing kept when it holds nothing past `base`, where it started); then `git worktree remove` WITHOUT --force (git refuses a worktree that is still dirty: it is
// kept then, and false with `error`). `kept_ref` gets the ref when one was written ("" nothing to keep).
// Only worktrees under root_dir; never reset, never forced.
// how git names the worktree at `path` (`git worktree list`): the spelling it was made with, which on
// Windows may be the folder's short (8.3) or long name; `path` when git lists none that is that folder
std::string registered_worktree(const fs::path& repo, const fs::path& path);

bool retire_worktree(const fs::path& cwd, const fs::path& path, const fs::path& root_dir, const std::string& base, const std::string& keep_ref, std::string& kept_ref,
	std::string& error);
// The files of a worktree a removal would lose: ignored by git (an .env the bot wrote, a local database), not
// what a build or an install makes again (node_modules, build...), not the same as in `checkout`. Folders end
// in '/'. false: git could not tell (treat it as files at risk)
bool at_risk_files(const fs::path& worktree, const fs::path& checkout, std::vector<std::string>& out);
// a retired run's worktree made again at `path` from the ref that keeps it (to look at it, or apply it after all)
bool restore_worktree(const fs::path& cwd, const fs::path& path, const fs::path& root_dir, const std::string& ref, std::string& error);
// the files `list` (relative to `repo`) as they are now, copied into `dir` (emptied first; one not there is left out)
bool save_files(const fs::path& repo, const std::vector<std::string>& list, const fs::path& dir);
// An applied run taken out of the folder again: `saved` holds the files before and after it ("before" / "after",
// save_files). All or nothing: what the user changed since stays, unless it is in the same lines (refused).
bool undo_apply(const fs::path& cwd, const fs::path& saved, std::string& error);
// the refs kept for discarded runs (refs/odin/worktrees/*) of the repository `cwd` is in, with their
// commits' times (seconds)
struct KeptRefInfo {
	std::string name;
	int64_t time = 0;
};
std::vector<KeptRefInfo> kept_refs(const fs::path& cwd);
// those refs deleted (only names under refs/odin/worktrees/); how many went
size_t delete_kept_refs(const fs::path& cwd, const std::vector<std::string>& refs);
// an applied run's ref deleted when what it keeps is exactly what was applied (`git diff base ref` is
// `applied`): nothing unapplied is lost; true when it went
bool drop_applied_ref(const fs::path& cwd, const std::string& base, const std::string& ref, const std::string& applied);
// a folder is in a git repository (a worktree for a bot's run can be made from it)
bool in_git_repo(const fs::path& folder);

} // namespace ed::flow
