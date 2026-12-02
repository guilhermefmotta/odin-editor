// Debug adapters and launch configurations, read from TOML (the format of the
// Odin editor's editor.toml):
//
//   [[dap.adapters]]                 [[launch]]
//   id = "lldb"                      name = "Debug editor"
//   command = ["lldb-dap"]           adapter = "lldb"
//   languages = ["c", "cpp"]         program = "${workspace}/build/editor"
//                                    cwd = "${workspace}"
//                                    args = ["--flag"]
//                                    stop_on_entry = false
//                                    attach_pid = 0          (attach instead of launch)
//                                    host = "127.0.0.1"      (attach over TCP)
//                                    port = 0
//
// Files, later ones first: <workspace>/.odin/launch.toml (.custom_editor/launch.toml before the rename),
// <workspace>/editor.toml, the user's editor.toml. The Odin editor parsed
// these sections but never used them; here they drive F5.
#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace ed::dap {

namespace fs = std::filesystem;

struct AdapterConfig {
	std::string id;
	std::vector<std::string> command;
	std::vector<std::string> languages;
};

struct LaunchConfig {
	std::string name;
	std::string adapter; // id of an AdapterConfig; empty: the default adapter
	std::string program, cwd;
	std::vector<std::string> args;
	bool stop_on_entry = false;
	int attach_pid = 0;
	std::string host;
	int port = 0;

	bool is_attach() const { return attach_pid > 0 || port > 0; }
};

struct DebugConfigs {
	std::vector<AdapterConfig> adapters;
	std::vector<LaunchConfig> launches;

	// reads every file that exists; earlier entries win on equal ids / names
	static DebugConfigs load(const fs::path& workspace, const fs::path& user_toml);
	const AdapterConfig* adapter(const std::string& id) const;
};

// ${workspace}, ${file}, ${fileDirname}, ${fileBasenameNoExtension}
std::string expand_variables(const std::string& text, const fs::path& workspace, const fs::path& file);

// The adapter found on this machine when none is configured: lldb-dap (PATH,
// then `xcrun --find lldb-dap` on macOS), lldb-vscode, codelldb. Blocks: call
// it from a worker thread.
std::optional<AdapterConfig> detect_default_adapter();

} // namespace ed::dap
