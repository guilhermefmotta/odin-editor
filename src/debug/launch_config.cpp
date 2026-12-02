#include "debug/launch_config.hpp"

#include "core/files.hpp"
#include "core/process.hpp"

#include <cctype>
#include <cstdlib>
#include <string_view>

namespace ed::dap {

namespace {

std::string_view trim(std::string_view s) {
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
	return s;
}

std::string scalar(std::string_view raw) {
	raw = trim(raw);
	if (!raw.empty() && raw.front() == '"') {
		std::string out;
		for (size_t i = 1; i < raw.size(); ++i) {
			if (raw[i] == '\\' && i + 1 < raw.size()) {
				out += raw[++i];
				continue;
			}
			if (raw[i] == '"') break;
			out += raw[i];
		}
		return out;
	}
	if (const size_t hash = raw.find('#'); hash != std::string_view::npos) raw = trim(raw.substr(0, hash));
	return std::string(raw);
}

std::vector<std::string> string_array(std::string_view raw) {
	std::vector<std::string> items;
	raw = trim(raw);
	if (raw.empty() || raw.front() != '[') return items;
	size_t i = 1;
	while (i < raw.size()) {
		const size_t open = raw.find('"', i);
		if (open == std::string_view::npos) break;
		size_t close = open + 1;
		while (close < raw.size() && (raw[close] != '"' || raw[close - 1] == '\\')) ++close;
		if (close >= raw.size()) break;
		items.emplace_back(raw.substr(open + 1, close - open - 1));
		i = close + 1;
	}
	return items;
}

void load_file(const fs::path& path, DebugConfigs& out) {
	std::string text;
	if (!files::read(path, text)) return;
	enum class Section { Other, Adapter, Launch } section = Section::Other;
	AdapterConfig adapter;
	LaunchConfig launch;
	auto flush = [&] {
		if (section == Section::Adapter && !adapter.id.empty() && !out.adapter(adapter.id)) out.adapters.push_back(adapter);
		if (section == Section::Launch && !launch.name.empty()) {
			bool known = false;
			for (const auto& l : out.launches) known |= l.name == launch.name;
			if (!known) out.launches.push_back(launch);
		}
		adapter = {};
		launch = {};
	};
	size_t start = 0;
	while (start <= text.size()) {
		size_t end = text.find('\n', start);
		if (end == std::string::npos) end = text.size();
		const std::string_view line = trim(std::string_view(text).substr(start, end - start));
		start = end + 1;
		if (line.empty() || line.front() == '#') continue;
		if (line.front() == '[') {
			flush();
			if (line == "[[dap.adapters]]") section = Section::Adapter;
			else if (line == "[[launch]]") section = Section::Launch;
			else section = Section::Other;
			continue;
		}
		const size_t eq = line.find('=');
		if (eq == std::string_view::npos || section == Section::Other) continue;
		const std::string key(trim(line.substr(0, eq)));
		const std::string_view raw = line.substr(eq + 1);
		if (section == Section::Adapter) {
			if (key == "id") adapter.id = scalar(raw);
			else if (key == "command") adapter.command = trim(raw).starts_with("[") ? string_array(raw) : std::vector<std::string>{ scalar(raw) };
			else if (key == "languages") adapter.languages = string_array(raw);
		} else {
			const std::string value = scalar(raw);
			if (key == "name") launch.name = value;
			else if (key == "adapter") launch.adapter = value;
			else if (key == "program") launch.program = value;
			else if (key == "cwd") launch.cwd = value;
			else if (key == "args") launch.args = string_array(raw);
			else if (key == "stop_on_entry") launch.stop_on_entry = value == "true";
			else if (key == "attach_pid") launch.attach_pid = std::atoi(value.c_str());
			else if (key == "host") launch.host = value;
			else if (key == "port") launch.port = std::atoi(value.c_str());
		}
	}
	flush();
}

bool in_path(const std::string& program) {
#ifdef _WIN32
	const ProcessResult r = Process::run({ "where", program }, {});
#else
	const ProcessResult r = Process::run({ "/bin/sh", "-c", "command -v \"$0\"", program }, {});
#endif
	return r.started && r.exit_code == 0 && !r.out.empty();
}

} // namespace

DebugConfigs DebugConfigs::load(const fs::path& workspace, const fs::path& user_toml) {
	DebugConfigs configs;
	if (!workspace.empty()) {
		load_file(workspace / ".odin" / "launch.toml", configs);
		load_file(workspace / ".custom_editor" / "launch.toml", configs); // its folder before the rename
		load_file(workspace / "editor.toml", configs);
	}
	load_file(user_toml, configs);
	return configs;
}

const AdapterConfig* DebugConfigs::adapter(const std::string& id) const {
	for (const auto& a : adapters) {
		if (a.id == id) return &a;
	}
	return nullptr;
}

std::string expand_variables(const std::string& text, const fs::path& workspace, const fs::path& file) {
	const std::pair<std::string, std::string> vars[] = {
		{ "${workspace}", files::generic(workspace) },
		{ "${workspaceFolder}", files::generic(workspace) },
		{ "${file}", files::generic(file) },
		{ "${fileDirname}", files::generic(file.parent_path()) },
		{ "${fileBasenameNoExtension}", file.stem().string() },
	};
	std::string out = text;
	for (const auto& [name, value] : vars) {
		for (size_t at; (at = out.find(name)) != std::string::npos;) out.replace(at, name.size(), value);
	}
	return out;
}

std::optional<AdapterConfig> detect_default_adapter() {
	for (const char* name : { "lldb-dap", "lldb-vscode" }) {
		if (in_path(name)) return AdapterConfig{ "lldb", { name }, { "c", "cpp", "odin", "rust", "zig" } };
	}
#ifdef __APPLE__
	const ProcessResult xcrun = Process::run({ "xcrun", "--find", "lldb-dap" }, {});
	if (xcrun.started && xcrun.exit_code == 0) {
		std::string path(trim(xcrun.out));
		if (!path.empty()) return AdapterConfig{ "lldb", { path }, { "c", "cpp", "odin", "rust", "zig" } };
	}
#endif
	if (in_path("codelldb")) return AdapterConfig{ "codelldb", { "codelldb" }, { "c", "cpp", "rust" } };
	return std::nullopt;
}

} // namespace ed::dap
