// Dev Containers (docs/remote.md, "Dev Containers"): a folder with .devcontainer/devcontainer.json
// opened inside a container. This file is the pure part: the configuration (JSONC: comments and
// trailing commas allowed), its variables, and the docker command lines that create, start, find,
// rebuild and stop the container, and the transport that runs the editor's server in it
// (`docker exec -i <container> sh -c '<bootstrap>'`). It runs nothing: devcontainer_ui runs the
// commands on the docker's host (this computer, or an SSH host through its connection).
//
// The spec's basics are supported: image, build (dockerfile, context, args, target) / dockerFile,
// dockerComposeFile + service (+ runServices), workspaceFolder, workspaceMount, mounts, runArgs,
// containerUser / remoteUser, containerEnv / remoteEnv, forwardPorts, postCreateCommand /
// postStartCommand, overrideCommand, shutdownAction. Not supported (ignored): features,
// customizations, initializeCommand, onCreateCommand, updateContentCommand, hostRequirements.
// When the `devcontainer` CLI is on PATH (and [remote] devcontainer_cli is on) `devcontainer up`
// does the creation instead (it knows features); its JSON answer gives the container.
#pragma once

#include "core/json.hpp"

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ed::remote::devcontainer {

// a lifecycle command: a shell string ("npm ci"), an argv (["npm", "ci"]) or named ones run in turn
struct Command {
	std::vector<std::vector<std::string>> argvs; // each to run; a string becomes {"sh", "-c", text}
	bool empty() const { return argvs.empty(); }
};

struct Config {
	std::string name;
	// image / Dockerfile
	std::string image;
	std::string dockerfile, context; // relative to the config's folder ("" context: that folder)
	std::vector<std::pair<std::string, std::string>> build_args;
	std::string build_target;
	// Docker Compose
	std::vector<std::string> compose_files; // relative to the config's folder
	std::string service;
	std::vector<std::string> run_services;
	// the container
	std::string workspace_folder; // where the folder is in the container
	std::string workspace_mount;  // a --mount spec ("" the default bind of the folder)
	std::vector<std::string> mounts; // --mount specs
	std::vector<std::string> run_args;
	std::string container_user, remote_user;
	std::vector<std::pair<std::string, std::string>> container_env, remote_env;
	std::vector<int> forward_ports;
	Command post_create, post_start;
	bool override_command = true;
	std::string shutdown_action; // "none", "stopContainer", "stopCompose" ("" the default of its kind)

	bool compose() const { return !compose_files.empty(); }
	// the user the editor's server runs as ("" the container's default)
	const std::string& user() const { return remote_user.empty() ? container_user : remote_user; }
};

// JSONC -> JSON: // and /* */ comments out (not inside strings), trailing commas before } ] out
std::string strip_jsonc(std::string_view text);
// devcontainer.json's text; nullopt with `error` when it is not readable or names no image /
// Dockerfile / compose file
std::optional<Config> parse(std::string_view text, std::string& error);

// where a folder's configuration can be, relative to it, in the order they are tried
// (".devcontainer/devcontainer.json", ".devcontainer.json"); a ".devcontainer/<name>/devcontainer.json"
// is found by listing (`subfolder_config`)
std::vector<std::string> config_candidates();
std::string subfolder_config(std::string_view name);

// ---- variables ----
struct Vars {
	std::string local_folder;     // the folder on the docker's host
	std::string container_folder; // workspaceFolder in the container
	std::string devcontainer_id;
	std::map<std::string, std::string> local_env; // ${localEnv:NAME}
};
// ${localWorkspaceFolder}, ${localWorkspaceFolderBasename}, ${containerWorkspaceFolder},
// ${containerWorkspaceFolderBasename}, ${localEnv:NAME[:default]}, ${devcontainerId}; others kept
std::string substitute(std::string_view text, const Vars& vars);
// every string of the configuration substituted (workspaceFolder first: others refer to it)
void substitute_all(Config& config, Vars& vars);

// ---- the folder's container ----
// "/srv/acme" (POSIX or a Windows path) -> "acme"
std::string basename_of(std::string_view folder);
// a stable id of a folder + configuration (the labels and the names use it)
std::string id_for(std::string_view folder, std::string_view config_file);
// the container's name: "ced-acme-1a2b3c" (docker's alphabet)
std::string container_name(std::string_view folder, std::string_view config_file);
// the image built from a Dockerfile: "ced-acme-1a2b3c-image"
std::string image_name(std::string_view folder, std::string_view config_file);
// the compose project: "acme_devcontainer" (as VS Code names it)
std::string compose_project(std::string_view folder);
// the default workspaceFolder: "/workspaces/<basename>"
std::string default_workspace_folder(std::string_view folder);

// the docker command lines (argv; `docker` is the CLI: "docker" or a path). `config_dir`: the
// folder of devcontainer.json on the docker's host (relative paths are taken from it)
struct Commands {
	std::string docker = "docker";
	std::string folder;      // the workspace folder on the docker's host
	std::string config_file; // devcontainer.json on the docker's host
	std::string config_dir;

	// the container of this folder, if one exists: one line "<id>\t<name>\t<state>"
	std::vector<std::string> find_existing() const;
	// a Dockerfile build ({} for an image or compose configuration)
	std::vector<std::string> build(const Config& c, bool no_cache) const;
	// `docker run -d …` of an image / Dockerfile configuration
	std::vector<std::string> run(const Config& c) const;
	// `docker compose … up -d [--build] [services]`
	std::vector<std::string> compose_up(const Config& c, bool build) const;
	// the service's container of a compose configuration: lines "<name>"
	std::vector<std::string> compose_find(const Config& c) const;
	std::vector<std::string> compose_down(const Config& c) const;
	std::vector<std::string> compose_stop(const Config& c) const;
	std::vector<std::string> start(const std::string& container) const;
	std::vector<std::string> stop(const std::string& container) const;
	std::vector<std::string> remove(const std::string& container) const;
	// a lifecycle command in the container (as the remote user, in the workspace folder, with remoteEnv)
	std::vector<std::string> exec(const Config& c, const std::string& container, const std::vector<std::string>& argv) const;
	// `devcontainer up --workspace-folder <folder>` (the CLI)
	std::vector<std::string> cli_up(bool rebuild) const;
};

// the line of find_existing(): {id, name, state}; nullopt for an empty / odd line
struct Existing {
	std::string id, name, state;
	bool running() const { return state == "running"; }
};
std::optional<Existing> parse_existing(std::string_view output);

// `devcontainer up`'s JSON answer ({"outcome":"success","containerId":…,"remoteUser":…,
// "remoteWorkspaceFolder":…}, after log lines); nullopt with `error` when it failed
struct CliResult {
	std::string container_id, remote_user, remote_workspace_folder;
};
std::optional<CliResult> parse_cli_up(std::string_view output, std::string& error);

// the transport: `docker exec -i [-u user] [-e K=V…] <container> sh -c <script>`
std::vector<std::string> exec_transport(const std::string& docker, const std::string& container, const std::string& user,
	const std::vector<std::string>& env, const std::string& script);
// POSIX shell quoting of one word ('…' with ' as '\'')
std::string shell_quote(std::string_view word);
// argv as one POSIX shell command line (each word quoted when it needs it)
std::string shell_join(const std::vector<std::string>& argv);

// ---- what the editor remembers of a container target (<config>/remote/containers/<name>.json) ----
struct Record {
	std::string container;   // its name
	std::string host;        // the docker's SSH host key ("" this computer)
	std::string folder;      // the workspace folder on the docker's host
	std::string config_file; // devcontainer.json on the docker's host
	std::string workspace;   // the folder in the container
	std::string user;        // the remote user ("" the container's default)
	std::vector<std::string> env; // remoteEnv "K=V"
	std::vector<int> forward_ports;
	bool compose = false;
	std::string shutdown_action;
	Json to_json() const;
	static Record from_json(const Json& json);
};

} // namespace ed::remote::devcontainer
