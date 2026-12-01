// Where a workspace's files live (docs/remote.md, "Targets"): this computer, a host over SSH, a
// WSL distribution, a Dev Container (of this computer's docker or a host's). Remote paths travel
// through the editor as URIs, "ssh://alice@example.com:2222/home/alice/acme/main.c",
// "wsl://Ubuntu/home/alice/acme", "ctr://acme-dev-app/workspaces/acme",
// "ctr://acme-dev-app@acme-dev/workspaces/acme" (a container of the docker of SSH host acme-dev);
// these functions are the only ones that take them apart. Pure code: no Raven, no I/O but the files they are asked to read.
#pragma once

#include "core/json.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ed::remote {

namespace fs = std::filesystem;

struct Target {
	enum class Kind { Local, Ssh, Wsl, Container };
	Kind kind = Kind::Local;
	std::string host;   // ssh: a ~/.ssh/config alias or a host name; container: the docker's SSH host ("" this computer)
	std::string user;   // ssh: optional
	int port = 0;       // ssh: 0 = the default (or the config's)
	std::string distro; // wsl
	std::string container; // container: its name (or id)

	bool local() const { return kind == Kind::Local; }
	// "ssh://alice@example.com:2222", "wsl://Ubuntu", "ctr://acme-app", "ctr://acme-app@acme-dev"; "" for Local
	std::string key() const;
	// "SSH: acme-dev", "WSL: Ubuntu", "Container: acme-app", "Container: acme-app on acme-dev", "Local"
	std::string label() const;
	// a short badge of the kind: "SSH", "WSL", "Container", "Local"
	std::string badge() const;
	// what ssh connects to: "alice@example.com" (the port goes in -p)
	std::string ssh_destination() const;
	// a container's docker host: the SSH target it runs on, or Local
	Target docker_host() const;
	bool operator==(const Target& other) const { return key() == other.key(); }

	// "alice@example.com:2222", "acme-dev", "ssh://acme-dev", "wsl://Ubuntu", "ctr://acme-app[@acme-dev]";
	// nullopt when unreadable
	static std::optional<Target> parse(std::string_view text);
};

// ---- URIs -------------------------------------------------------------------------------------

// "ssh://...", "wsl://..." or "ctr://..." (also the "ssh:/host/..." lexically_normal() makes of one)
bool is_uri(std::string_view path);
// a path of the editor (fs::path) that is a URI
bool is_remote_path(const fs::path& path);

struct Split {
	Target target;
	std::string path; // the remote absolute POSIX path ("/" at least)
};
// a URI into its target and remote path; nullopt when it is not one
std::optional<Split> split(std::string_view uri);
std::optional<Split> split_path(const fs::path& uri);
// the URI of a remote path on a target ("ssh://acme-dev" + "/srv/acme" -> "ssh://acme-dev/srv/acme")
std::string join(const Target& target, std::string_view remote_path);
// the key of a URI's target ("" when not a URI)
std::string key_of(std::string_view uri);
// the canonical spelling of a URI (two slashes, the path normalized); other paths unchanged
std::string canonical(std::string_view path);

// "/a/./b//c/../d" -> "/a/b/d"; relative paths are taken from "/"
std::string normalize_posix(std::string_view path);
// the parent of a remote POSIX path ("/" stays "/")
std::string parent_posix(std::string_view path);
std::string join_posix(std::string_view folder, std::string_view name);

// ---- ~/.ssh/config, WSL, the remote platform ---------------------------------------------------

// the Host aliases of an ssh config text (patterns with * ? ! skipped), in order, no duplicates;
// "Include" lines are followed when `base` is given (relative to it), one level deep
std::vector<std::string> ssh_config_hosts(std::string_view text, const fs::path& base = {});
// `wsl.exe -l -q` output (UTF-16LE, maybe with a BOM, CR LF) -> the distribution names
std::vector<std::string> parse_wsl_list(std::string_view raw);
// "Linux" "x86_64" -> "linux-x86_64"; "Darwin" "arm64" -> "darwin-arm64"; "" when unknown
std::string platform_id(std::string_view uname_s, std::string_view uname_m);
// this build's platform id
std::string local_platform_id();

// ---- recent hosts (<config>/remote-hosts.json) ------------------------------------------------

struct RecentHost {
	std::string target; // its key
	int64_t last = 0;   // seconds since the epoch
	std::vector<std::string> folders; // remote paths, most recent first
};
class RecentHosts {
public:
	static constexpr size_t kMaxHosts = 20, kMaxFolders = 10;
	bool load(const fs::path& file);
	bool save(const fs::path& file) const;
	// a connection (and a folder opened there) moves the host first
	void touch(const Target& target, std::string_view folder, int64_t now);
	void forget(std::string_view key);
	const std::vector<RecentHost>& list() const { return hosts_; }
	const RecentHost* find(std::string_view key) const;
	Json to_json() const;
	static RecentHosts from_json(const Json& json);

private:
	std::vector<RecentHost> hosts_;
};

} // namespace ed::remote
