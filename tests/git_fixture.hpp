// Repositories made for the status engine's tests and benchmark (git/status_engine): real git
// repositories in a scratch folder, built with the git command line (no user configuration:
// the identity and the default branch are given on each command).
#pragma once

#include "core/files.hpp"
#include "core/process.hpp"

#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace fixture {

namespace fs = std::filesystem;

inline ed::ProcessResult git(const fs::path& cwd, std::vector<std::string> args, bool quiet = false) {
	std::vector<std::string> argv = { "git", "-c", "user.name=Test", "-c", "user.email=test@example.com", "-c", "init.defaultBranch=main",
		"-c", "commit.gpgsign=false", "-c", "core.autocrlf=false", "-c", "protocol.file.allow=always", "-c", "advice.detachedHead=false" };
	argv.insert(argv.end(), args.begin(), args.end());
	ed::ProcessResult r = ed::Process::run(argv, cwd);
	if (!quiet && (!r.started || r.exit_code != 0)) {
		std::string line;
		for (const auto& a : args) line += a + " ";
		std::printf("  (git %sin %s: %d %s)\n", line.c_str(), cwd.generic_string().c_str(), r.exit_code, r.err.c_str());
	}
	return r;
}

inline void write(const fs::path& file, const std::string& text) {
	std::error_code error;
	fs::create_directories(file.parent_path(), error);
	ed::files::write(file, text);
}

inline void fresh(const fs::path& dir) {
	std::error_code error;
	fs::remove_all(dir, error);
	fs::create_directories(dir, error);
}

// a repository with `files` committed files under a few folders
inline void make_repo(const fs::path& dir, int files, const std::string& seed = "x") {
	fresh(dir);
	git(dir, { "init", "-q" });
	for (int i = 0; i < files; ++i) {
		const std::string folder = i % 3 == 0 ? "src/main/java/com/acme" : i % 3 == 1 ? "internal/service" : "docs";
		write(dir / folder / ("file" + std::to_string(i) + ".txt"), seed + " line " + std::to_string(i) + "\nsecond line\n");
	}
	write(dir / "README.md", "# " + seed + "\n");
	write(dir / ".gitignore", "node_modules/\ntarget/\nbuild/\ndist/\n*.log\n");
	git(dir, { "add", "-A" });
	git(dir, { "commit", "-q", "-m", "initial" });
}

} // namespace fixture
