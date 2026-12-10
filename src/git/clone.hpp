// "Clone a repository…" (app/clone_sheet): the side that needs no window. What the user typed or
// pasted read as a git URL (https, ssh, scp-style, git://, file://, a local path; a forge's web page
// of a branch too), the folder it lands in, git clone's --progress lines read into a fraction, its
// errors told in words (auth, not found, the folder exists, the network), the user's repositories
// listed through glab / gh, and the clone itself: one child process (git, or glab / gh repo clone for
// a repository picked from their list) that a cancel stops (that process and what it started, nothing
// else). A remote destination (ssh://, wsl://, ctr://) clones on that host: the process routing of
// core/process runs it there.
#pragma once

#include "ci/ci_model.hpp"
#include "core/process.hpp"

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ed::clone {

namespace fs = std::filesystem;

// ---- URLs ----------------------------------------------------------------------------------------

struct Url {
	enum class Kind : uint8_t { Invalid, Https, Ssh, Git, File };
	Kind kind = Kind::Invalid;
	std::string url;    // what git is given ("https://github.com/acme/app.git", "git@host:group/app.git")
	std::string host;   // "github.com" (lowercase; "" for a local path)
	std::string path;   // "acme/app", "group/sub/app" (no .git)
	std::string name;   // the repository's name: "app"
	std::string branch; // a web page of a branch ("…/tree/dev", "…/-/tree/dev"): "dev"
	ci::Forge forge = ci::Forge::None;
	bool ok() const { return kind != Kind::Invalid; }
};
// text typed or pasted -> a URL git can clone (whitespace trimmed; "github.com/acme/app" taken as https;
// a forge's web page of the repository or of a branch made its clone URL); Invalid when it is not one.
// `gitlab_hosts` / `github_hosts`: the self-hosted forges of glab's / gh's configuration
Url parse_url(std::string_view text, const std::vector<std::string>& gitlab_hosts = {}, const std::vector<std::string>& github_hosts = {});
// the clipboard holds a URL worth offering (one line, a scheme or git@, a repository path)
bool looks_like_url(std::string_view text);
// a folder name from a repository name: what a file system takes ("my app" -> "my-app"); "repo" when nothing is left
std::string folder_name(std::string_view name);

// ---- progress ------------------------------------------------------------------------------------

struct Progress {
	std::string phase;       // "Receiving objects", "Resolving deltas", "Updating files", "Cloning"
	int percent = -1;        // of the phase (-1 unknown)
	double fraction = 0.0;   // of the whole clone, 0..1
	std::string detail;      // "450/1000, 1.20 MiB | 2.30 MiB/s"
	std::string line;        // the last line, as git wrote it
};
// git clone --progress's stderr, chunk by chunk (lines end with \r while a phase moves, \n at its end)
class ProgressParser {
public:
	// true when what is shown changed
	bool feed(std::string_view chunk);
	const Progress& progress() const { return progress_; }
	// what git said (every complete line, the progress lines left out), for the error message
	const std::string& messages() const { return messages_; }

private:
	bool line(std::string_view text);
	std::string partial_;
	Progress progress_;
	std::string messages_;
};
// one progress line read ("Receiving objects:  45% (450/1000), 1.20 MiB | 2.30 MiB/s"); nullopt when it is not one
std::optional<Progress> parse_progress_line(std::string_view line);

// ---- errors --------------------------------------------------------------------------------------

enum class Error : uint8_t { None, Auth, NotFound, Exists, Network, Branch, Cancelled, NoGit, Other };
struct Failure {
	Error kind = Error::None;
	std::string message; // for the user: what happened and what to do
};
// git's (or glab's / gh's) stderr and exit code -> what failed
Failure classify(std::string_view stderr_text, int exit_code);

// ---- the user's repositories (glab / gh) ---------------------------------------------------------

struct Repo {
	ci::Forge forge = ci::Forge::None;
	std::string host;        // "github.com", "gitlab.acme.io"
	std::string full;        // "acme/app", "group/sub/app"
	std::string name;        // "app"
	std::string owner;       // "acme", "group/sub" (the org / group: the filter)
	std::string description;
	bool is_private = false, fork = false, archived = false;
	std::string updated;     // ISO 8601 (pushed / last activity), newest first
	std::string ssh_url, https_url, default_branch;
};
// gh api user/repos (REST) or gh repo list / search repos --json (GraphQL names): an array
std::vector<Repo> parse_github(std::string_view json, const std::string& host = "github.com");
// glab api projects (REST): an array
std::vector<Repo> parse_gitlab(std::string_view json, const std::string& host = "gitlab.com");
// newest first (stable)
void sort_recent(std::vector<Repo>& repos);
// the owners / groups, each once, the most repositories first
std::vector<std::string> owners(const std::vector<Repo>& repos);
// filtered by a query (name / full path / description, case-insensitive, every word) and an owner ("" any)
std::vector<const Repo*> filter(const std::vector<Repo>& repos, std::string_view query, std::string_view owner);

// "3 h ago", "yesterday", "12 Mar 2025" for an ISO 8601 time (UTC), from `now` (epoch seconds)
std::string ago(const std::string& iso, long long now);

// the CLI's argv that lists them (`query` "": the most recent ones; an owner narrows gh's search)
std::vector<std::string> list_argv(ci::Forge forge, const std::string& host, const std::string& query, const std::string& owner);
// runs it (worker thread) and reads the answer; `error` says what failed (not installed, not logged in)
std::vector<Repo> fetch(ci::Forge forge, const std::string& host, const std::string& query, const std::string& owner, std::string& error);

// ---- branches ------------------------------------------------------------------------------------

// git ls-remote --symref <url> HEAD 'refs/heads/*': the branch names, the default one first
std::vector<std::string> parse_ls_remote(std::string_view out, std::string& default_branch);
// a repository's branches (worker thread): git ls-remote for a URL (no prompt), the forge's API for
// one picked from the list (`via`); the default one first
std::vector<std::string> branches(const std::string& url, ci::Forge via, const std::string& host, const std::string& full,
	std::string& default_branch, std::string& error);

// ---- the clone ------------------------------------------------------------------------------------

struct Options {
	std::string url;         // what git clones (parse_url().url, or the repository's ssh / https URL)
	fs::path dest;           // the new folder (a remote URI: cloned on that host)
	std::string branch;      // "" the default one
	bool shallow = false;    // --depth 1
	bool submodules = false; // --recurse-submodules
	// picked from glab's / gh's list: their `repo clone` (their auth); "" plain git
	ci::Forge via = ci::Forge::None;
	std::string via_host, via_full; // "gitlab.acme.io", "group/app"
};
// the argv (git clone --progress …, or glab / gh repo clone … -- --progress …) and its working folder
// (the destination's parent); extra environment in `env`
std::vector<std::string> clone_argv(const Options& o, fs::path& cwd, std::vector<std::string>& env);

// the destination cannot be used: it exists and holds something (local paths only; a remote one is
// left to git, whose error says it)
std::optional<Failure> check_destination(const fs::path& dest);

// One clone: started once, its progress and end reported on a reader thread (post_ui from there).
// cancel() stops that process (and its children: git-remote-https, ssh, index-pack) and the
// partial folder is removed.
class Job {
public:
	struct Result {
		bool ok = false;
		Failure failure;
		fs::path dest;
	};
	Job() = default;
	~Job();
	Job(const Job&) = delete;
	Job& operator=(const Job&) = delete;

	bool start(Options options, std::function<void(const Progress&)> on_progress, std::function<void(const Result&)> on_done);
	void cancel();
	bool running() const;
	const Options& options() const { return options_; }
	Progress progress() const;

private:
	struct State;
	Options options_;
	std::shared_ptr<State> state_;
	std::unique_ptr<Process> process_; // destroyed here (its reader thread calls back, never destroys it)
};

// synchronous (tests, the headless path): the whole clone, its last progress in `last`
Job::Result run(const Options& options, Progress* last = nullptr);

} // namespace ed::clone
