// Remote development, phase 2 (docs/remote.md, "Processes on a remote"): the modules that run
// tools (git, glab / gh, claude, ACP agents) keep calling Process::run / Process::spawn and
// files::read / write with the workspace's paths; for a ssh:// / wsl:// path these go to that
// target's Host:
//
//  - Process::run   -> Host::exec (worker threads only: it waits for the answer)
//  - Process::spawn -> Host::spawn (stdout / stderr apart, flow control acknowledged as it is read)
//  - files::read / write -> Host::read / write (worker threads only)
//
// Arguments that are URIs of the same target become its paths; a program named without a folder
// (other than git) runs through the remote's login shell (`sh -lc`), so ~/.profile's PATH finds
// claude / glab / gh as a terminal there would; the absolute paths `git rev-parse` and
// `git worktree list --porcelain` print come back as URIs. The UI thread never waits: a blocking
// call made on it fails at once (and says so on stderr).
#pragma once

#include "remote/fs_ops.hpp"
#include "remote/target.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace ed::remote {

namespace fs = std::filesystem;

// once, on the UI thread (the thread that must never wait on the network)
void install_routing();
// the calling thread may not wait on the network (the UI thread, once routing is installed)
bool blocking_forbidden();

// what Process::run / spawn run on the target `key` for `argv` (exposed for the tests)
std::vector<std::string> remote_argv(const std::vector<std::string>& argv, const std::string& key);
// the output of `argv` with the host paths it prints as URIs of `target` (rev-parse, worktree list)
std::string editor_paths_in_output(const std::vector<std::string>& argv, std::string out, const Target& target);

// worker threads: an editor path's (URI or local) stat / listing on its host; nullopt when it
// cannot be known (not connected, an error, the UI thread)
std::optional<FileStat> stat_blocking(const fs::path& path);
std::optional<std::vector<DirEntry>> list_blocking(const fs::path& path);

// an editor path for a path printed by a program that ran in `cwd`: on a remote target, the URI of
// that host path; locally the path itself
fs::path editor_path(const fs::path& cwd, const std::string& host_path);
// the host path of an editor path ("/srv/acme" for "ssh://acme-dev/srv/acme"), the path itself locally
std::string host_path(const fs::path& path);

} // namespace ed::remote
