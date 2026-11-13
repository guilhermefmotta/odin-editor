// The folders of a workspace and the paths shown for their files.
//
// One folder: paths are relative to it ("src/main.c"), as always. Several
// (a .ced-workspace file): each folder is a root with a name (its folder name,
// made unique) and paths start with it ("api/src/main.rs", "web/app/page.tsx"),
// so the explorer, quick open, search and mentions show which project a file
// belongs to. WorkspaceRoots is a plain value: workers take a copy.
//
// A workspace file is JSON:
//   { "folders": [ { "path": "api" }, { "path": "../web", "name": "frontend" } ] }
// with paths relative to the file (absolute paths work too).
#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ed {

namespace fs = std::filesystem;

struct WorkspaceRoot {
	fs::path path; // absolute
	std::string name;
	// linked by a Claude session (a worktree, another repository): shown and indexed,
	// never written to the .ced-workspace file until kept
	bool linked = false;
	bool worktree = false;
	std::string note; // who linked it ("Claude · fix the menu")
};

class WorkspaceRoots {
public:
	WorkspaceRoots() = default;
	// names: the given ones, else the folder names; made unique ("app", "app (2)")
	explicit WorkspaceRoots(const std::vector<fs::path>& folders, const std::vector<std::string>& names = {});

	const std::vector<WorkspaceRoot>& list() const { return roots_; }
	bool empty() const { return roots_.empty(); }
	size_t size() const { return roots_.size(); }
	bool multi() const { return roots_.size() > 1; }
	const fs::path& primary() const;

	// the root holding a path (the deepest one), -1 outside all of them
	int root_of(const fs::path& path) const;
	// the shown path: relative to its root, prefixed by the root's name when there
	// are several; the whole path ('/' separators) when outside every root
	std::string relative(const fs::path& path) const;
	// back from a shown path
	fs::path absolute(std::string_view shown) const;

	bool operator==(const WorkspaceRoots& other) const;

	// the linked flag of a root (WorkspaceRoots is otherwise built from folders and names)
	void mark_linked(size_t index, bool worktree, std::string note);

private:
	std::vector<WorkspaceRoot> roots_;
};

// a .ced-workspace file
struct WorkspaceFile {
	static constexpr const char* kExtension = ".ced-workspace";
	std::vector<fs::path> folders; // absolute
	std::vector<std::string> names; // "" where none was given

	static bool is_workspace_file(const fs::path& path);
	// text of the file and the folder it is in (relative paths resolve there)
	static std::optional<WorkspaceFile> parse(std::string_view text, const fs::path& base);
	static std::optional<WorkspaceFile> load(const fs::path& file);
	// paths written relative to the file when below its folder
	std::string to_text(const fs::path& base) const;
	bool save(const fs::path& file) const;
};

} // namespace ed
