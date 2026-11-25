// Run targets, the pure part (no widgets, no processes): what can be run in a place
// (a repository / worktree folder) and how, and what a running program's log says.
//
//   Docker Compose   docker-compose.yml / compose.yaml / compose.yml (+ docker-compose.override.yml)
//                    one target per service, and one for every service; their ports, the
//                    volumes that map a container's paths back to the host's (for the logs)
//   Go               a `package main` (main.go, cmd/<name>/) of a module (go.mod above)
//   Maven            a pom.xml with spring-boot-maven-plugin: ./mvnw spring-boot:run
//   Gradle           bootRun (Spring Boot) or run (the application plugin)
//   yours            [[run]] name / command / cwd / env in editor.toml
#pragma once

#include "core/json.hpp"

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ed::run {

namespace fs = std::filesystem;

struct Volume {
	std::string host;      // absolute (relative ones resolved against the compose file's folder)
	std::string container; // "/app"
};

struct Target {
	enum class Kind : uint8_t { Compose, ComposeAll, Go, Maven, Gradle, User };
	Kind kind = Kind::User;
	std::string id;    // stable: kind, folder and name ("go:/w/api:./cmd/api", "compose:/w/docker-compose.yml:api")
	std::string name;  // what the list shows: "api", "go run ./cmd/api", "mvnw spring-boot:run"
	std::string place; // the place's folder name
	fs::path root;     // the place
	fs::path cwd;
	std::vector<std::string> argv; // a program's command (not Compose)
	std::vector<std::string> env;  // "KEY=value" (a .env file, [[run]] env)
	// Compose
	std::vector<fs::path> compose_files; // the file, then its override
	std::string service;                 // "" every service
	std::vector<std::string> ports;      // "8080:80"
	std::vector<Volume> volumes;         // its bind mounts (every service's for ComposeAll)
	std::vector<std::string> depends_on;
	bool healthcheck = false;
	bool docker() const { return kind == Kind::Compose || kind == Kind::ComposeAll; }
};

// --- Compose ---------------------------------------------------------------------------------

// A small YAML subset (block maps and lists, scalars, quoted strings, flow lists, comments) as
// JSON: what compose files use. Anchors, tags and multi-line scalars are left as text / skipped.
Json parse_yaml(std::string_view text);
// one compose project's services from its files (later files override earlier ones), as
// `docker compose config --format json` gives them: {"services": {...}} normalised
struct ComposeService {
	std::string name, image, build;
	std::vector<std::string> ports;
	std::vector<Volume> volumes;
	std::vector<std::string> depends_on;
	bool healthcheck = false;
};
std::vector<ComposeService> compose_services(const Json& config, const fs::path& folder);
// the services of compose files read as YAML (no docker needed)
std::vector<ComposeService> compose_services_from_yaml(const std::vector<std::string>& texts, const fs::path& folder);

// `docker compose ps --format json` (an array, or one object per line): service -> its state
struct ServiceState {
	std::string service;
	std::string state;  // running, exited, restarting, created, paused, dead
	std::string health; // healthy, unhealthy, starting, ""
	int exit_code = 0;
	std::vector<std::string> ports; // "8080->80"
};
std::vector<ServiceState> parse_compose_ps(std::string_view output);

// a container's path on the host, through the longest matching volume ("" none)
std::string host_path(std::string_view container_path, const std::vector<Volume>& volumes);

// --- Detection -----------------------------------------------------------------------------

// files read through this (tests give a fake); empty: not there
using ReadFile = std::function<std::optional<std::string>(const fs::path&)>;
// the targets of one place; `list` gives a folder's entries (name, is_dir), `docker_config`
// the JSON of `docker compose config` for compose files (nullopt: read them as YAML)
using ListDir = std::function<std::vector<std::pair<std::string, bool>>(const fs::path&)>;
using ComposeConfig = std::function<std::optional<Json>(const std::vector<fs::path>& files)>;
std::vector<Target> detect(const fs::path& place, const ListDir& list, const ReadFile& read, const ComposeConfig& docker_config, bool windows);

// "KEY=value" lines of a .env file (comments, export, quotes)
std::vector<std::string> parse_dotenv(std::string_view text);
// [[run]] tables of an editor.toml: name, command (string or array), cwd, env (array "K=V")
std::vector<Target> user_targets(std::string_view toml, const fs::path& base);
// a command line split like a shell would (quotes, no expansion)
std::vector<std::string> split_command(std::string_view command);

// --- Logs ----------------------------------------------------------------------------------

// a place a log line points at: a Go panic frame (/app/x.go:42 +0x1d), file:line[:col]
// diagnostics, a Java / Kotlin stack frame (at pkg.Class.method(File.java:12))
struct LogLocation {
	std::string path;       // as written ("/app/internal/x.go", "File.java")
	std::string java_class; // "com.acme.api.Handler" for a stack frame ("" otherwise)
	int line = 0, column = 0;
};
std::vector<LogLocation> log_locations(std::string_view line);
// for a Java frame: the path its package gives ("com/acme/api/Handler.java"); "" otherwise
std::string java_source_path(const LogLocation& location);
// "api-1  | 2026-11-24T18:00:01.123Z text" (docker compose logs --timestamps): the time taken
// off ("api-1  | text"); other lines as they are
std::string without_timestamp(std::string_view line);

} // namespace ed::run
