#include "flow/worktrees.hpp"

#include "core/files.hpp"
#include "core/process.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <format>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string_view>
#include <vector>
#include <thread>

namespace ed::flow {

namespace {

constexpr uint64_t kMaxIncludedBytes = 64ull << 20;
constexpr size_t kMaxIncludedFiles = 2000;

std::string trimmed(std::string s) {
	while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
	return s;
}

// another git holds a lock of the repository (its index, a ref, its config): it did nothing yet
bool lock_held(const ProcessResult& r) {
	return r.exit_code != 0 && (r.err.find(".lock'") != std::string::npos || r.err.find("could not lock") != std::string::npos);
}

// several bots work on one repository: a command that finds git's lock held is run again, for about 3 s
ProcessResult git(const fs::path& dir, std::vector<std::string> args, std::string_view input = {}) {
	std::vector<std::string> argv = { "git", "-C", files::generic(dir) };
	argv.insert(argv.end(), args.begin(), args.end());
	ProcessResult r = Process::run(argv, dir, input);
	for (int wait = 50, tries = 0; tries < 7 && lock_held(r); ++tries, wait = std::min(wait * 2, 800)) {
		std::this_thread::sleep_for(std::chrono::milliseconds(wait));
		r = Process::run(argv, dir, input);
	}
	return r;
}

} // namespace

namespace {
// the spelling of git's entry for the worktree at `path`; "" when git lists none that is that folder
std::string listed_worktree(const fs::path& repo, const fs::path& path);
} // namespace

std::string registered_worktree(const fs::path& repo, const fs::path& path) {
	const std::string known = listed_worktree(repo, path);
	return known.empty() ? files::generic(path) : known;
}

namespace {
std::string listed_worktree(const fs::path& repo, const fs::path& path) {
	// Windows spells one folder short or long (C:/Users/RUNNER~1/... and C:/Users/runneradmin/...), and
	// neither weakly_canonical nor the spelling git recorded says which: the entry that is the same folder
	const ProcessResult list = git(repo, { "worktree", "list", "--porcelain" });
	if (list.exit_code == 0) {
		size_t at = 0;
		while (at < list.out.size()) {
			size_t nl = list.out.find('\n', at);
			if (nl == std::string::npos) nl = list.out.size();
			std::string_view line(list.out.data() + at, nl - at);
			if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
			if (line.rfind("worktree ", 0) == 0) {
				const std::string known(line.substr(9));
				std::error_code ec;
				if (fs::equivalent(fs::path(known), path, ec) && !ec) return known;
			}
			at = nl + 1;
		}
	}
	return {};
}

// a patch `git apply` reads back whatever the user's git config says: diff.noprefix / diff.mnemonicPrefix
// change its paths (a new file lands in the wrong folder), diff.external and textconv replace its text,
// diff.context = 0 makes one `git apply` refuses, diff.submodule one it cannot read. No renames: every path it
// touches is one of its files
std::vector<std::string> patch_args(std::vector<std::string> rest) {
	std::vector<std::string> args = { "diff", "--binary", "--no-color", "--no-ext-diff", "--no-textconv", "--no-renames", "--submodule=short", "--no-relative", "-U3",
		"--inter-hunk-context=0", "--src-prefix=a/", "--dst-prefix=b/" };
	args.insert(args.end(), rest.begin(), rest.end());
	return args;
}

// what a build or an install makes again
bool regenerable(const std::string& rel) {
	static constexpr std::string_view kFolders[] = { "node_modules", ".venv", "venv", "__pycache__", "target", "dist", "build", "out", ".next", ".nuxt", ".turbo",
		".cache", ".gradle", ".pytest_cache", ".mypy_cache", ".ruff_cache", ".tox", "Pods", "DerivedData", "coverage", "vendor", ".parcel-cache" };
	static constexpr std::string_view kEnds[] = { ".log", ".o", ".obj", ".pyc", ".class", ".tsbuildinfo", ".DS_Store", "Thumbs.db" };
	size_t at = 0;
	while (at < rel.size()) {
		const size_t slash = rel.find('/', at);
		if (slash == std::string::npos) break; // a file's own name is no folder
		const std::string_view part = std::string_view(rel).substr(at, slash - at);
		if (part.starts_with("build-") || part.starts_with("cmake-build") || std::find(std::begin(kFolders), std::end(kFolders), part) != std::end(kFolders)) return true;
		at = slash + 1;
	}
	return std::any_of(std::begin(kEnds), std::end(kEnds), [&](std::string_view e) { return rel.ends_with(e); });
}

bool same_content(const fs::path& a, const fs::path& b) {
	std::error_code ec;
	if (!fs::is_regular_file(a, ec) || !fs::is_regular_file(b, ec)) return false;
	const auto size = fs::file_size(a, ec);
	if (ec || size != fs::file_size(b, ec) || ec) return false;
	std::ifstream x(a, std::ios::binary), y(b, std::ios::binary);
	return x && y && std::equal(std::istreambuf_iterator<char>(x), std::istreambuf_iterator<char>(), std::istreambuf_iterator<char>(y));
}

std::string why(const ProcessResult& r) {
	std::string e = trimmed(r.err.empty() ? r.out : r.err);
	return e.empty() ? std::format("git exited with {}", r.exit_code) : e;
}

bool under(const fs::path& path, const fs::path& root) {
	const std::string p = files::generic(path.lexically_normal()), r = files::generic(root.lexically_normal());
	return !r.empty() && p.size() > r.size() + 1 && p.starts_with(r) && p[r.size()] == '/';
}

std::vector<std::string> split_nul(const std::string& text) {
	std::vector<std::string> out;
	for (size_t at = 0; at < text.size();) {
		const size_t end = std::min(text.find('\0', at), text.size());
		if (end > at) out.push_back(text.substr(at, end - at));
		at = end + 1;
	}
	return out;
}

// a mark of a file's content (FNV-1a and its size): was it changed since it was copied
std::string content_mark(const fs::path& file) {
	std::ifstream in(file, std::ios::binary);
	if (!in) return {};
	uint64_t h = 1469598103934665603ull, n = 0;
	for (std::istreambuf_iterator<char> it(in), end; it != end; ++it, ++n) h = (h ^ static_cast<unsigned char>(*it)) * 1099511628211ull;
	return std::format("{:016x}-{}", h, n);
}

// ---- .worktreeinclude ----
// what was copied for it, kept in the worktree's own git folder (it goes with it): "<mark> <path>\0"...
struct Included {
	std::string rel, mark;
};

fs::path included_file(const fs::path& worktree) {
	const ProcessResult dir = git(worktree, { "rev-parse", "--absolute-git-dir" });
	return dir.exit_code == 0 ? fs::path(trimmed(dir.out)) / "odin-included" : fs::path();
}

std::vector<Included> included_of(const fs::path& worktree) {
	std::vector<Included> out;
	std::string text;
	const fs::path file = included_file(worktree);
	if (file.empty() || !files::read(file, text)) return out;
	for (const std::string& line : split_nul(text))
		if (const size_t sp = line.find(' '); sp != std::string::npos) out.push_back({ line.substr(sp + 1), line.substr(0, sp) });
	return out;
}

// the ignored files `.worktreeinclude` lists (gitignore patterns) copied from `repo` into its worktree: only
// files in the repository's folder that git ignores, no link leading out of it, up to a size; `notes`: what was not
void copy_included(const fs::path& repo, const fs::path& worktree, std::string& notes) {
	std::error_code ec;
	const fs::path list = repo / ".worktreeinclude";
	const fs::file_status st = fs::symlink_status(list, ec);
	if (ec || !fs::exists(st)) return;
	if (!fs::is_regular_file(st)) {
		notes = ".worktreeinclude is not a plain file: ignored";
		return;
	}
	// git reads the patterns and walks the folder itself: nothing outside it is ever listed
	const ProcessResult listed = git(repo, { "ls-files", "--others", "--ignored", "--exclude-from=" + files::generic(list), "-z" });
	if (listed.exit_code != 0) {
		notes = ".worktreeinclude: " + why(listed);
		return;
	}
	if (listed.out.empty()) return;
	const std::vector<std::string> ignored = split_nul(git(repo, { "check-ignore", "-z", "--stdin" }, listed.out).out);
	const fs::path real_repo = fs::weakly_canonical(repo, ec), real_tree = fs::weakly_canonical(worktree, ec);
	std::string kept;
	uint64_t bytes = 0;
	size_t files_in = 0, big = 0, outside = 0;
	for (const std::string& rel : ignored) {
		if (rel.back() == '/') continue; // a repository of its own inside
		const fs::path from = repo / fs::path(rel), to = worktree / fs::path(rel);
		std::error_code e;
		const fs::file_status s = fs::symlink_status(from, e);
		if (e || !under(fs::weakly_canonical(from, e), real_repo) || e) {
			++outside;
			continue;
		}
		if (fs::is_symlink(s) && fs::read_symlink(from, e).is_absolute()) { // the worktree's would write the user's file
			++outside;
			continue;
		}
		if (!fs::is_symlink(s) && !fs::is_regular_file(s)) continue;
		const uint64_t size = fs::is_symlink(s) ? 0 : static_cast<uint64_t>(fs::file_size(from, e));
		if (e || files_in >= kMaxIncludedFiles || bytes + size > kMaxIncludedBytes) {
			++big;
			continue;
		}
		fs::create_directories(to.parent_path(), e);
		const fs::path real_to = fs::weakly_canonical(to.parent_path(), e);
		if (e || (real_to != real_tree && !under(real_to, real_tree)) || fs::exists(fs::symlink_status(to, e))) continue;
		e.clear();
		if (fs::is_symlink(s)) fs::copy_symlink(from, to, e);
		else fs::copy_file(from, to, e);
		if (e) continue;
		bytes += size;
		++files_in;
		kept += (fs::is_symlink(s) ? std::string("link") : content_mark(to)) + " " + rel + '\0';
	}
	if (!kept.empty())
		if (const fs::path file = included_file(worktree); !file.empty()) files::write(file, kept);
	if (big > 0) notes = std::format(".worktreeinclude: {} file{} left out (past {} MB or {} files)", big, big == 1 ? "" : "s", kMaxIncludedBytes >> 20, kMaxIncludedFiles);
	if (outside > 0) notes += std::format("{}{} link{} leading out of the repository not copied", notes.empty() ? ".worktreeinclude: " : "; ", outside, outside == 1 ? "" : "s");
}

constexpr auto kSetupLimit = std::chrono::minutes(10);

void add_note(std::string& notes, const std::string& text) { notes += (notes.empty() ? "" : "; ") + text; }

// the checkout's ignored folders the user wants shared, linked into the worktree; recorded as the copies are, so
// a link is never in a patch
void link_shared(const fs::path& repo, const fs::path& worktree, const std::vector<std::string>& links, std::string& notes) {
	std::string kept;
	for (std::string rel : links) {
		while (!rel.empty() && rel.back() == '/') rel.pop_back();
		const fs::path from = repo / fs::path(rel), to = worktree / fs::path(rel);
		std::error_code ec;
		if (rel.empty() || fs::path(rel).is_absolute() || !under(from, repo)) {
			add_note(notes, "not linked: " + rel + " is not inside the repository");
			continue;
		}
		if (!fs::is_directory(from, ec)) continue; // not there yet
		if (git(repo, { "check-ignore", "-q", "--", rel + "/" }).exit_code != 0) {
			add_note(notes, "not linked: git does not ignore " + rel);
			continue;
		}
		if (fs::exists(fs::symlink_status(to, ec))) continue;
		fs::create_directories(to.parent_path(), ec);
		ec.clear();
		fs::create_directory_symlink(fs::absolute(from), to, ec);
		if (ec) add_note(notes, "not linked: " + rel + " (" + ec.message() + ")");
		else kept += "link " + rel + '\0';
	}
	if (kept.empty()) return;
	const fs::path file = included_file(worktree);
	std::string before;
	if (!file.empty()) {
		files::read(file, before);
		files::write(file, before + kept);
	}
}

// the links of link_shared taken out (the link, never what it leads to): git would refuse to remove the worktree
void unlink_shared(const fs::path& worktree, const std::vector<Included>& included) {
	for (const Included& i : included) {
		std::error_code ec;
		const fs::path p = worktree / fs::path(i.rel);
		if (i.mark == "link" && fs::is_symlink(fs::symlink_status(p, ec)) && fs::read_symlink(p, ec).is_absolute() && !ec) fs::remove(p, ec);
	}
}

// the user's setup command in the new worktree; what it answered when it failed
void run_setup(const fs::path& repo, const fs::path& worktree, const std::string& command, std::string& notes) {
	if (command.empty()) return;
	struct Run {
		std::mutex mutex;
		std::condition_variable over;
		std::string out;
		int code = 0;
		bool done = false;
	};
	const auto run = std::make_shared<Run>();
#ifdef _WIN32
	const std::vector<std::string> argv = { "cmd.exe", "/d", "/c", command };
#else
	const std::vector<std::string> argv = { "/bin/sh", "-c", command };
#endif
	const std::unique_ptr<Process> p = Process::spawn_tree(argv, worktree,
		[run](std::string_view text) {
			std::lock_guard lock(run->mutex);
			run->out += text;
			if (run->out.size() > 16000) run->out.erase(0, run->out.size() - 8000);
		},
		[run](int code) {
			std::lock_guard lock(run->mutex);
			run->code = code;
			run->done = true;
			run->over.notify_all();
		},
		{ "ODIN_CHECKOUT=" + files::generic(repo) });
	if (!p) return add_note(notes, "the setup command did not start: " + command);
	std::unique_lock lock(run->mutex);
	if (!run->over.wait_for(lock, kSetupLimit, [&] { return run->done; })) {
		lock.unlock();
		p->kill();
		return add_note(notes, "the setup command was stopped after 10 minutes: " + command);
	}
	if (run->code == 0) return;
	std::string last = trimmed(run->out);
	if (const size_t nl = last.rfind('\n'); nl != std::string::npos) last = last.substr(nl + 1);
	add_note(notes, std::format("the setup command failed (exit {}): {}{}", run->code, command, last.empty() ? "" : ": " + last.substr(0, 200)));
}

// everything the worktree holds in its own index, but what .worktreeinclude brought (a bot that stops ignoring
// an .env, or adds it by hand, must not put it in a patch or a commit of Odin's)
ProcessResult index_all(const fs::path& worktree, const std::vector<Included>& included) {
	ProcessResult r = git(worktree, { "add", "-A" });
	for (size_t at = 0; r.exit_code == 0 && at < included.size(); at += 200) {
		std::vector<std::string> args = { "--literal-pathspecs", "rm", "--cached", "-f", "-q", "--ignore-unmatch", "--" };
		for (size_t i = at; i < std::min(at + 200, included.size()); ++i) args.push_back(included[i].rel);
		r = git(worktree, args);
	}
	return r;
}

const std::vector<std::string> kCommit = { "-c", "user.name=Odin", "-c", "user.email=odin@localhost", "-c", "commit.gpgsign=false" };
std::vector<std::string> as_odin(std::vector<std::string> rest) {
	std::vector<std::string> args = kCommit;
	args.insert(args.end(), rest.begin(), rest.end());
	return args;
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
	const ProcessResult head = git(repo, { "rev-parse", "--verify", "-q", "HEAD" });
	if (head.exit_code != 0) {
		out.error = "the repository has no commit yet";
		return out;
	}
	// the user's current state as a commit (their uncommitted tracked changes), else HEAD. A stash that could not
	// be made (a merge under way) is an error: the bot would start without the user's changes and not know it
	const ProcessResult stash = git(repo, { "stash", "create", "odin fan-out base" });
	if (stash.exit_code != 0) {
		out.error = "your uncommitted changes could not be read (" + why(stash) + ")";
		return out;
	}
	std::string base = trimmed(stash.out);
	if (base.empty()) base = trimmed(head.out);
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
	const ProcessResult added = copied > 0 ? git(path, { "add", "-A" }) : ProcessResult{};
	if (copied > 0 && (added.exit_code != 0 || git(path, { "diff", "--cached", "--quiet" }).exit_code != 0)) {
		const ProcessResult commit = added.exit_code != 0 ? added
			: git(path, as_odin({ "commit", "--no-verify", "-q", "-m", "odin: the folder as the user had it (untracked files included)" }));
		const std::string start = trimmed(git(path, { "rev-parse", "HEAD" }).out);
		if (commit.exit_code != 0 || start.empty()) {
			// the user's own new files would read as the bot's. Forced, the one place it is right: no bot ran in it,
			// all it holds is the copies made a moment ago
			out.error = "your untracked files could not be carried (" + why(commit) + ")";
			git(repo, { "worktree", "remove", "--force", registered_worktree(repo, path) });
			git(repo, { "worktree", "prune" });
			return out;
		}
		base = start;
	}
	copy_included(repo, path, out.note);
	if (const WorktreeSetup setup = worktree_setup(repo); !setup.command.empty() || !setup.links.empty()) {
		link_shared(repo, path, setup.links, out.note);
		run_setup(repo, path, setup.command, out.note);
		// what it changed in the project's files (a lockfile) is part of the start, not the bot's work
		if (!setup.command.empty() && index_all(path, included_of(path)).exit_code == 0 && git(path, { "diff", "--cached", "--quiet" }).exit_code != 0 &&
			git(path, as_odin({ "commit", "--no-verify", "-q", "-m", "odin: the worktree's setup command" })).exit_code == 0) {
			if (const std::string start = trimmed(git(path, { "rev-parse", "HEAD" }).out); !start.empty()) base = start;
		}
	}
	out.top = files::generic(path);
	out.base = base;
	// the same subfolder as the caller's (a project of a monorepo)
	const fs::path rel = fs::path(files::generic(cwd)).lexically_relative(fs::path(files::generic(repo)));
	out.path = rel.empty() || rel == "." || rel.string().starts_with("..") ? out.top : files::generic(path / rel);
	return out;
}

WorktreeSetup worktree_setup(const fs::path& cwd) {
	WorktreeSetup out;
	if (const ProcessResult r = git(cwd, { "config", "--get", "odin.worktreeSetup" }); r.exit_code == 0) out.command = trimmed(r.out);
	if (const ProcessResult r = git(cwd, { "config", "-z", "--get-all", "odin.worktreeLink" }); r.exit_code == 0) out.links = split_nul(r.out);
	return out;
}

bool set_worktree_setup(const fs::path& cwd, const WorktreeSetup& setup, std::string& error) {
	auto ok = [&](const ProcessResult& r, bool unset) {
		if (r.exit_code == 0 || (unset && r.exit_code == 5)) return true; // 5: there was nothing to unset
		error = why(r);
		return false;
	};
	if (setup.command.empty() ? !ok(git(cwd, { "config", "--local", "--unset-all", "odin.worktreeSetup" }), true)
							  : !ok(git(cwd, { "config", "--local", "--replace-all", "odin.worktreeSetup", setup.command }), false))
		return false;
	if (!ok(git(cwd, { "config", "--local", "--unset-all", "odin.worktreeLink" }), true)) return false;
	for (const std::string& l : setup.links)
		if (!l.empty() && !ok(git(cwd, { "config", "--local", "--add", "odin.worktreeLink", l }), false)) return false;
	return true;
}

WorktreeResult make_branch_worktree(const fs::path& cwd, const std::string& name, const std::string& from) {
	WorktreeResult out;
	const ProcessResult top = git(cwd, { "rev-parse", "--show-toplevel" });
	if (top.exit_code != 0) {
		out.error = "not a git repository: " + files::generic(cwd);
		return out;
	}
	const fs::path here = fs::path(trimmed(top.out));
	// from a worktree: beside the main checkout, not inside or beside the worktree
	const ProcessResult common = git(here, { "rev-parse", "--path-format=absolute", "--git-common-dir" });
	const fs::path dir = common.exit_code == 0 ? fs::path(trimmed(common.out)) : fs::path();
	const fs::path repo = dir.filename() == ".git" ? dir.parent_path() : here;
	const bool request = name.size() > 1 && (name[0] == '#' || name[0] == '!') && name.find_first_not_of("0123456789", 1) == std::string::npos;
	const std::string branch = request ? (name[0] == '#' ? "pr-" : "mr-") + name.substr(1) : name;
	if (branch.empty() || branch.front() == '-' || git(repo, { "check-ref-format", "--branch", branch }).exit_code != 0) {
		out.error = "not a branch name: " + name;
		return out;
	}
	std::string folder;
	for (char c : branch) folder += std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == '.' ? c : '-';
	const fs::path root = repo.parent_path() / (repo.filename().string() + "-worktrees"), path = root / folder;
	std::error_code ec;
	if (fs::exists(path, ec)) {
		out.error = "already exists: " + files::generic(path);
		return out;
	}
	auto has = [&](const std::string& ref) { return git(repo, { "rev-parse", "--verify", "-q", ref + "^{commit}" }).exit_code == 0; };
	const bool origin = git(repo, { "remote", "get-url", "origin" }).exit_code == 0;
	const bool local = has("refs/heads/" + branch);
	if (request) {
		if (local) {
			out.error = "the branch " + branch + " is already here: use its name";
			return out;
		}
		const std::string ref = (name[0] == '#' ? "refs/pull/" : "refs/merge-requests/") + name.substr(1) + "/head";
		if (const ProcessResult f = git(repo, { "fetch", "-q", "origin", ref + ":refs/heads/" + branch }); f.exit_code != 0) {
			out.error = name + " could not be read from origin (" + why(f) + ")";
			return out;
		}
	} else if (origin && !local) {
		if (const ProcessResult f = git(repo, { "fetch", "-q", "origin" }); f.exit_code != 0) out.note = "origin was not reached: from what was already here";
	}
	std::vector<std::string> args = { "worktree", "add" };
	if (request || local) args.insert(args.end(), { files::generic(path), branch });
	else if (has("refs/remotes/origin/" + branch)) args.insert(args.end(), { "--track", "-b", branch, files::generic(path), "origin/" + branch });
	else {
		std::string start = from;
		if (start.empty()) start = has("refs/remotes/origin/HEAD") ? "origin/HEAD" : "HEAD";
		else if (start.front() == '-' || !has(start)) {
			if (start.front() == '-' || !has("refs/remotes/origin/" + start)) {
				out.error = "no such branch or commit: " + from;
				return out;
			}
			start = "origin/" + start;
		}
		args.insert(args.end(), { "--no-track", "-b", branch, files::generic(path), start });
	}
	fs::create_directories(root, ec);
	if (const ProcessResult add = git(repo, args); add.exit_code != 0) {
		out.error = why(add);
		return out;
	}
	const WorktreeSetup setup = worktree_setup(repo);
	std::string notes;
	copy_included(repo, path, notes);
	link_shared(repo, path, setup.links, notes);
	run_setup(repo, path, setup.command, notes);
	if (!notes.empty()) add_note(out.note, notes);
	out.top = files::generic(path);
	out.base = trimmed(git(path, { "rev-parse", "HEAD" }).out);
	const fs::path rel = fs::path(files::generic(cwd)).lexically_relative(fs::path(files::generic(here)));
	const fs::path sub = rel.empty() || rel == "." || rel.string().starts_with("..") ? path : path / rel;
	out.path = files::generic(fs::is_directory(sub, ec) ? sub : path);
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
	const ProcessResult add = index_all(wt, included_of(wt));
	if (add.exit_code != 0) {
		error = why(add);
		return false;
	}
	const ProcessResult diff = git(wt, patch_args({ "--cached", base }));
	if (diff.exit_code != 0) {
		error = why(diff);
		return false;
	}
	patch = diff.out;
	files_out = split_nul(git(wt, { "diff", "--cached", "--name-only", "--no-renames", "--no-relative", "--no-color", "-z", base }).out);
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
	const ProcessResult check = git(repo, { "apply", "--check", "--binary", "--whitespace=nowarn", "-" }, patch);
	if (check.exit_code != 0) {
		error = why(check);
		return false;
	}
	const ProcessResult apply = git(repo, { "apply", "--binary", "--whitespace=nowarn", "-" }, patch);
	if (apply.exit_code != 0) {
		error = why(apply);
		return false;
	}
	return true;
}

bool at_risk_files(const fs::path& worktree, const fs::path& checkout, std::vector<std::string>& out) {
	out.clear();
	const ProcessResult ignored = git(worktree, { "ls-files", "--others", "--ignored", "--exclude-standard", "--directory", "-z" });
	if (ignored.exit_code != 0) return false;
	const std::vector<Included> included = included_of(worktree);
	// the user's checkout has it: the same, or the copy .worktreeinclude made of it, not changed here
	auto safe = [&](const std::string& rel) {
		if (checkout.empty()) return false;
		if (same_content(worktree / fs::path(rel), checkout / fs::path(rel))) return true;
		std::error_code ec;
		const auto it = std::find_if(included.begin(), included.end(), [&](const Included& i) { return i.rel == rel; });
		if (it == included.end() || !fs::exists(fs::symlink_status(checkout / fs::path(rel), ec))) return false;
		if (it->mark == "link") return fs::is_symlink(fs::symlink_status(worktree / fs::path(rel), ec));
		return content_mark(worktree / fs::path(rel)) == it->mark;
	};
	for (const std::string& rel : split_nul(ignored.out)) {
		if (regenerable(rel)) continue;
		if (rel.back() != '/') {
			if (!safe(rel)) out.push_back(rel);
			continue;
		}
		// a folder ignored whole: at risk when one of its files is
		std::error_code ec;
		size_t seen = 0;
		bool risk = false;
		for (fs::recursive_directory_iterator it(worktree / fs::path(rel), ec), end; !ec && it != end && !risk; it.increment(ec)) {
			std::error_code e;
			if (fs::is_directory(it->symlink_status(e))) continue;
			const std::string inside = files::generic(it->path().lexically_relative(worktree));
			risk = ++seen > 5000 || (!regenerable(inside) && !safe(inside));
		}
		if (risk || ec) out.push_back(rel);
	}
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
	const std::vector<Included> included = included_of(path);
	if (index_all(path, included).exit_code != 0) {
		error = "could not read the worktree's changes: kept at " + files::generic(path);
		return false;
	}
	if (git(path, { "diff", "--cached", "--quiet" }).exit_code != 0) {
		const ProcessResult commit = git(path, as_odin({ "commit", "--no-verify", "-q", "-m", "odin: a bot's worktree, kept when it was removed" }));
		if (commit.exit_code != 0) {
			error = "could not keep the worktree's changes (" + why(commit) + "): kept at " + files::generic(path);
			return false;
		}
	}
	// its HEAD kept under the ref when it moved from where the worktree started (the bot's work, committed)
	std::string head = trimmed(git(path, { "rev-parse", "HEAD" }).out);
	const std::string start = base.empty() ? std::string() : trimmed(git(path, { "rev-parse", "--verify", "-q", base + "^{commit}" }).out);
	// (a commit of the bot's own that holds a file of .worktreeinclude: its history is not kept, one commit without it is)
	if (!included.empty() && !start.empty() && head != start) {
		std::vector<std::string> args = { "--literal-pathspecs", "log", "--format=%H", "-1", start + "..HEAD", "--" };
		for (const Included& i : included) args.push_back(i.rel);
		const ProcessResult had = git(path, args);
		if (had.exit_code != 0 || !trimmed(had.out).empty()) {
			const ProcessResult one = git(path, as_odin({ "commit-tree", "HEAD^{tree}", "-p", start, "-m", "odin: a bot's worktree, kept when it was removed" }));
			if (one.exit_code != 0 || trimmed(one.out).empty()) {
				error = "could not keep the worktree's changes (" + why(one) + "): kept at " + files::generic(path);
				return false;
			}
			head = trimmed(one.out);
		}
	}
	if (!head.empty() && head != start && !keep_ref.empty()) {
		if (git(repo, { "update-ref", keep_ref, head }).exit_code != 0) {
			error = "could not keep the worktree's changes under " + keep_ref + ": kept at " + files::generic(path);
			return false;
		}
		kept_ref = keep_ref;
	}
	// the files git ignores are in no commit and git deletes them without a word: they keep the folder (never
	// put under the ref: an .env in the repository's objects would be a secret stored there)
	std::vector<std::string> risk;
	if (!at_risk_files(path, repo, risk)) {
		error = "could not check the worktree's ignored files: kept at " + files::generic(path);
		return false;
	}
	if (!risk.empty()) {
		error = std::format("it holds {}{} (ignored by git, nowhere else): kept at {}", risk.front(), risk.size() > 1 ? std::format(" and {} more", risk.size() - 1) : std::string(),
			files::generic(path));
		return false;
	}
	// no --force: git refuses a worktree that is still dirty (it is kept then). git knows a worktree by the path
	// it was made with (registered_worktree: Windows spells one folder short or long)
	unlink_shared(path, included);
	const std::string where = registered_worktree(repo, path);
	ProcessResult rm = git(repo, { "worktree", "remove", where });
	if (rm.exit_code != 0 && !included.empty()) {
		// a file of .worktreeinclude the bot made git stop ignoring: the copy goes when it is as the user has it
		size_t gone = 0;
		for (const Included& i : included)
			if (same_content(path / fs::path(i.rel), repo / fs::path(i.rel)) && fs::remove(path / fs::path(i.rel), ec)) ++gone;
		if (gone > 0) rm = git(repo, { "worktree", "remove", where });
	}
#ifdef _WIN32
	// Windows: a process that just ended (the bot's engine, a tool it ran) may hold the folder a moment longer
	for (int attempt = 0; rm.exit_code != 0 && (rm.err + rm.out).find("Permission denied") != std::string::npos && attempt < 5; ++attempt) {
		std::this_thread::sleep_for(std::chrono::milliseconds(200 << attempt));
		rm = git(repo, { "worktree", "remove", where });
	}
#endif
	if (rm.exit_code != 0 && (rm.err + rm.out).find("not a working tree") != std::string::npos && listed_worktree(repo, path).empty()) {
		// an earlier attempt got halfway (Windows: a process still held a file of the folder): git forgot the
		// worktree, its folder stayed. Everything in it is committed and kept above, no ignored file at risk:
		// the rest of the folder goes, again while the lock lasts
		for (int attempt = 0; attempt < 6; ++attempt) {
			fs::remove_all(path, ec);
			if (!fs::exists(path, ec)) break;
			std::this_thread::sleep_for(std::chrono::milliseconds(200 << attempt));
		}
		if (!fs::exists(path, ec)) rm.exit_code = 0;
	}
	if (rm.exit_code != 0) rm.err += "\n(git worktree list: " + trimmed(git(repo, { "worktree", "list", "--porcelain" }).out) + ")";
	if (rm.exit_code != 0) {
		error = why(rm) + " (kept at " + files::generic(path) + ")";
		return false;
	}
	git(repo, { "worktree", "prune" });
	return true;
}

bool restore_worktree(const fs::path& cwd, const fs::path& path, const fs::path& root_dir, const std::string& ref, std::string& error) {
	std::error_code ec;
	if (!under(path, root_dir) || !ref.starts_with("refs/odin/worktrees/")) {
		error = "not a worktree Odin made: " + files::generic(path);
		return false;
	}
	if (fs::exists(path, ec)) {
		error = "already exists: " + files::generic(path);
		return false;
	}
	const ProcessResult top = git(cwd, { "rev-parse", "--show-toplevel" });
	if (top.exit_code != 0) {
		error = "not a git repository: " + files::generic(cwd);
		return false;
	}
	fs::create_directories(root_dir, ec);
	const ProcessResult add = git(fs::path(trimmed(top.out)), { "worktree", "add", "--detach", files::generic(path), ref });
	if (add.exit_code != 0) error = why(add);
	return add.exit_code == 0;
}

// ---- Undo of an applied run ----

bool save_files(const fs::path& repo, const std::vector<std::string>& list, const fs::path& dir) {
	std::error_code ec;
	fs::remove_all(dir, ec);
	ec.clear();
	fs::create_directories(dir, ec);
	if (ec) return false;
	for (const std::string& rel : list) {
		const fs::path from = repo / fs::path(rel), to = dir / fs::path(rel);
		const fs::file_status st = fs::symlink_status(from, ec);
		ec.clear();
		if (!fs::exists(st)) continue;
		fs::create_directories(to.parent_path(), ec);
		if (fs::is_symlink(st)) fs::copy_symlink(from, to, ec);
		else if (fs::is_regular_file(st)) fs::copy_file(from, to, ec);
		if (ec) return false;
	}
	return true;
}

bool undo_apply(const fs::path& cwd, const fs::path& saved, std::string& error) {
	const ProcessResult top = git(cwd, { "rev-parse", "--show-toplevel" });
	std::error_code ec;
	if (top.exit_code != 0 || !fs::is_directory(saved / "before", ec) || !fs::is_directory(saved / "after", ec)) {
		error = top.exit_code != 0 ? "not a git repository: " + files::generic(cwd) : std::string("what the files were before is not kept any more");
		return false;
	}
	// what applying changed, as a patch, taken out: a later edit elsewhere in the files stays, one in the same
	// lines makes git refuse (nothing changes then)
	const ProcessResult diff = git(saved, patch_args({ "--no-index", "before", "after" })); // (1: they differ)
	if (diff.exit_code != 0 && diff.exit_code != 1) {
		error = why(diff);
		return false;
	}
	if (diff.out.empty()) return true;
	const fs::path repo(trimmed(top.out));
	for (const bool check : { true, false }) {
		std::vector<std::string> args = { "apply", "-R", "-p2", "--binary", "--whitespace=nowarn" };
		if (check) args.push_back("--check");
		args.push_back("-");
		const ProcessResult r = git(repo, args, diff.out);
		if (r.exit_code == 0) continue;
		error = why(r);
		return false;
	}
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
	const ProcessResult diff = git(repo, patch_args({ base, ref }));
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
