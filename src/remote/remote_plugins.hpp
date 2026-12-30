// Plugins in a remote workspace (docs/plans/plugins.md B1 "Remote", P6): in an ssh / wsl / Dev
// Container workspace a plugin's code runs on the remote, next to odin-server, so it sees the
// remote's files and processes (as language servers do):
//
//  - odin-plugin-host (the Lua host, P3) is installed beside odin-server
//    (~/.odin-server/<version>/odin-plugin-host) the first time a plugin needs it, from the copy the
//    package carries (remote/<os>-<arch>/odin-plugin-host, as the servers);
//  - a plugin's folder is copied to ~/.odin-server/<version>/plugins/<id>/<version>/ (a native
//    plugin only when its package has a build for the remote's platform);
//  - the program is started through the connection (Host::spawn: stdio over the channel, flow
//    control acknowledged) and speaks the same JSON-RPC as locally; its workspace.* requests are
//    served by the editor through the Host of the path (plugins/remote_workspace), and it
//    inherits ODIN_IPC from the server: the editor bridge it forwards (ipc/call), as for `--mcp` there.
#pragma once

#include "plugins/native_plugin.hpp"
#include "remote/host.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace ed::remote {

namespace fs = std::filesystem;

inline constexpr const char* kPluginHostExe = "odin-plugin-host"; // P3's target

// "macos-arm64" (a manifest's platform) <-> "darwin-arm64" (the servers' folders)
std::string server_platform_of(const std::string& native_platform);
std::string native_platform_of(const std::string& server_platform);

// this editor's copy of odin-plugin-host for a host platform ("linux-x86_64"): ODIN_REMOTE_BINARIES,
// <exe dir>/remote/<p>/, a .app's Resources/remote/<p>/, a build tree's dist/remote/<p>/, and for
// this machine's platform the one beside the editor. Empty when none (`looked`: where it looked).
fs::path locate_plugin_host_binary(const std::string& platform, std::vector<std::string>& looked);

// next to the server executable on the host ("/home/a/.odin-server/1.2/odin-server")
std::string remote_plugin_host_path(const std::string& server_exe);
std::string remote_plugin_dir(const std::string& server_exe, const std::string& id, const std::string& version);

// the host's platform ("linux-x86_64") from `uname -s -m` there
void detect_platform(const std::shared_ptr<Host>& host, std::function<void(Result<std::string>)> done);

// a local file to `remote_path` on the host (folders made, written atomically, mode 755 when
// `executable`), unless the same file is there already (size and `cksum`); value: true when it was copied
void install_file(const std::shared_ptr<Host>& host, const fs::path& local, const std::string& remote_path, bool executable,
	std::function<void(Result<bool>)> done);

// odin-plugin-host beside odin-server on the host, installed when missing: done gets its path there
void ensure_plugin_host(const std::shared_ptr<Host>& host, std::function<void(Result<std::string>)> done);

// a plugin's folder copied to remote_plugin_dir (the `native` programs made executable; files
// already there are not sent again; at most 64 MiB): done gets the remote folder
void stage_plugin(const std::shared_ptr<Host>& host, const fs::path& local_dir, const std::string& id, const std::string& version,
	const plugins::NativeMap& native, std::function<void(Result<std::string>)> done);

// a native plugin for the host: its platform detected, the build for it resolved (an error when the
// package has none), the folder staged; done gets the program's path there
void stage_native_plugin(const std::shared_ptr<Host>& host, const fs::path& local_dir, const std::string& id, const std::string& version,
	const plugins::NativeMap& native, std::function<void(Result<std::string>)> done);

// starts plugin programs on the host (ODIN_IPC is in the server's environment already)
plugins::Spawner remote_spawner(std::shared_ptr<Host> host);

// odin-plugin-host itself on the host, installed first when missing: its stdio, for P3's host_client
// in a remote workspace (instead of Process::spawn beside the editor). Each Lua plugin's folder goes
// there with stage_plugin; plugin.load's `dir` is then the folder it answers.
void start_plugin_host(const std::shared_ptr<Host>& host, plugins::TransportCallbacks callbacks,
	std::function<void(Result<std::shared_ptr<plugins::PluginTransport>>)> done);

// the CRC the POSIX `cksum` tool prints
uint32_t posix_cksum(std::string_view data);

} // namespace ed::remote
