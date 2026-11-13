// Source breakpoints, kept per workspace in the config folder
// (debug/<hash of the workspace path>.txt, one "line|path" per breakpoint).
#pragma once

#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace ed::dap {

namespace fs = std::filesystem;

class BreakpointStore {
public:
	void load(const fs::path& workspace);
	void save() const;

	// returns true when the breakpoint is now set
	bool toggle(const std::string& path, int line); // line 1-based
	bool has(const std::string& path, int line) const;
	void clear();
	void clear_file(const std::string& path);
	const std::set<int>& lines(const std::string& path) const;
	// path -> lines; paths with '/' separators
	const std::map<std::string, std::set<int>>& all() const { return by_file_; }
	size_t count() const;

	// the line the adapter really used ("verified" moves a breakpoint to code)
	void move(const std::string& path, int from_line, int to_line);

private:
	fs::path file_;
	std::map<std::string, std::set<int>> by_file_;
};

} // namespace ed::dap
