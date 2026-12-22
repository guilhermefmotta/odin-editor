#include "debug/breakpoints.hpp"

#include "core/files.hpp"
#include "core/path_key.hpp"

#include <cstdio>
#include <format>
#include <functional>
#include <sstream>

namespace ed::dap {

void BreakpointStore::load(const fs::path& workspace) {
	by_file_.clear();
	const fs::path dir = files::config_dir() / "debug";
	std::error_code error;
	fs::create_directories(dir, error);
	const std::string key = workspace.empty() ? "no-workspace" : pathkey::stable_name(files::generic(workspace));
	file_ = dir / (key + ".txt");
	if (!workspace.empty()) // named by std::hash before (another name with another compiler): renamed once
		files::adopt_legacy(file_, dir / std::format("{:016x}.txt", std::hash<std::string>{}(files::generic(workspace))));
	std::string text;
	if (!files::read(file_, text)) return;
	std::istringstream in(text);
	std::string line;
	while (std::getline(in, line)) {
		const size_t bar = line.find('|');
		if (bar == std::string::npos) continue;
		const int number = std::atoi(line.substr(0, bar).c_str());
		if (number > 0) by_file_[line.substr(bar + 1)].insert(number);
	}
}

void BreakpointStore::save() const {
	if (file_.empty()) return;
	std::string out;
	for (const auto& [path, lines] : by_file_) {
		for (int line : lines) out += std::format("{}|{}\n", line, path);
	}
	files::write(file_, out);
}

bool BreakpointStore::toggle(const std::string& path, int line) {
	auto& lines = by_file_[path];
	const bool set = lines.erase(line) == 0;
	if (set) lines.insert(line);
	if (lines.empty()) by_file_.erase(path);
	save();
	return set;
}

bool BreakpointStore::has(const std::string& path, int line) const {
	const auto it = by_file_.find(path);
	return it != by_file_.end() && it->second.contains(line);
}

void BreakpointStore::clear() {
	by_file_.clear();
	save();
}

void BreakpointStore::clear_file(const std::string& path) {
	by_file_.erase(path);
	save();
}

const std::set<int>& BreakpointStore::lines(const std::string& path) const {
	static const std::set<int> none;
	const auto it = by_file_.find(path);
	return it == by_file_.end() ? none : it->second;
}

size_t BreakpointStore::count() const {
	size_t n = 0;
	for (const auto& [path, lines] : by_file_) n += lines.size();
	return n;
}

void BreakpointStore::move(const std::string& path, int from_line, int to_line) {
	const auto it = by_file_.find(path);
	if (it == by_file_.end() || from_line == to_line || !it->second.erase(from_line)) return;
	it->second.insert(to_line);
	save();
}

} // namespace ed::dap
