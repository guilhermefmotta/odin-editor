// Dev Containers in the window (docs/remote.md, "Dev Containers"): "Reopen in Container", "Open
// Folder in Container…", "Rebuild Container", "Reopen Folder Locally", "Close Container". The
// docker commands of src/remote/devcontainer run on the docker's host: this computer for a local
// folder, the SSH host for a folder there (through its connection, as git or glab do); then the
// window's target becomes the container (ctr://<name>[@<host>]/<workspaceFolder>) and the editor's
// server runs in it through `docker exec -i`. What the target needs to connect (the remote user,
// remoteEnv) and to come back (the folder, its host) is kept in <config>/remote/containers/<name>.json.
#pragma once

#include "remote/devcontainer.hpp"
#include "remote/target.hpp"

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace ed {

class EditorApp;
class RemoteUi;

class DevContainers {
public:
	DevContainers(EditorApp& app, RemoteUi& ui);
	~DevContainers();
	void init();

	// the window's folder (a local folder or an SSH host's) in its container; `rebuild`: removed and
	// created again (the image built again too)
	void reopen(bool rebuild);
	// a folder chosen first (a system dialog here; the remote folder picker on an SSH host)
	void open_folder();
	void open_folder_at(const std::filesystem::path& folder, bool rebuild = false);
	// back to the folder on its host (this computer or the SSH host)
	void reopen_locally();
	// back, and the container stopped (its shutdownAction)
	void close();

	// what a container target connects with (the remote user, remoteEnv)
	static std::optional<remote::devcontainer::Record> record(const remote::Target& target);
	// the target connected: its forwardPorts forwarded
	void connected(const remote::Target& target);
	// the workspace changed: a folder with a devcontainer.json is offered "Reopen in Container" once
	void workspace_changed();

	// tests (EDITOR_RUN remote:container:<folder>)
	bool busy() const { return busy_; }

private:
	struct Plan;
	void run(std::shared_ptr<Plan> plan);
	static std::filesystem::path record_file(const std::string& container);

	EditorApp& app_;
	RemoteUi& ui_;
	bool busy_ = false;
	std::string offered_; // the folder last offered "Reopen in Container"
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace ed
