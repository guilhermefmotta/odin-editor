// workspace.* of a plugin when the workspace is remote (docs/plans/plugins.md B1, P6): its folders,
// reads, writes, find and search answered through the Host each path lives on (remote/host), for the Lua
// plugins and the native ones alike. plugins/host_client checked the permission by name first (the same
// table as everywhere); what a path may reach is checked here, on the machine it is on.
//
// A plugin that runs on the remote speaks of the remote's own paths ("/home/alice/acme/x.c"): an absolute
// path is one of the workspace's machine, a relative one is in the first folder, an editor URI
// ("ssh://acme-dev/home/alice/...") is taken as it is. Links are followed there before a path is judged.
#pragma once

#include "core/json.hpp"
#include "plugins/native_plugin.hpp"

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace ed::plugins {

namespace fs = std::filesystem;

struct WorkspaceScope {
	std::vector<fs::path> roots;      // the workspace's folders as the editor names them (URIs of a remote)
	bool remote = false;              // the plugin runs on the first folder's machine
	std::string plugin_dir;           // its own folder there (readable), "" not known
	std::vector<std::string> granted; // what the user approved
};

struct ResolvedPath {
	fs::path editor;     // as the editor names it
	bool inside = false; // in one of the workspace's folders
	bool own = false;    // in the plugin's own folder
	std::string error;   // no path, "..", no folder open
};
// by name only (links are followed later, on the machine)
ResolvedPath resolve_plugin_path(const WorkspaceScope& scope, const std::string& raw);

// answers workspace.folders / read / write / find / search (on any thread); false: another method
bool serve_workspace(const std::shared_ptr<const WorkspaceScope>& scope, const std::string& method, const Json& params, RpcPeer::Reply reply);

} // namespace ed::plugins
