// One connection to a remote target (docs/remote.md, "Processes" and "Connection states"): the
// transport child process (ssh -T, wsl.exe, or CUSTOM_EDITOR_REMOTE_TRANSPORT), the bootstrap
// that installs the server on first use, the version handshake, reconnecting with backoff.
// Requests made while it is not connected fail at once with DISCONNECTED. Pure code: no Raven;
// listeners run on the connection's threads (post_ui from there).
#pragma once

#include "remote/channel.hpp"
#include "remote/target.hpp"

#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace ed::remote {

namespace fs = std::filesystem;

struct ServerInfo {
	int protocol = 0;
	std::string version, os, arch, home, user, hostname;
	long pid = 0;
	std::string exe; // the server's executable on the remote (it is also `--mcp`)
	std::string ipc; // the editor bridge's endpoint there ("" when it could not listen)
	// a persistent server (docs/remote.md, "Persistent terminals"): the terminals outlive the transport
	bool persist = false;
	int keep_minutes = 0;
	uint64_t exe_size = 0; // the installed binary's size (compared with the one this editor would install)
	// the installed server is not this editor's build (another version or another binary of the
	// same version): it works (same protocol); "Update Server" reinstalls it
	bool stale = false;
	std::string stale_why;
};

struct ConnectOptions {
	// replaces "ssh ... host" / "wsl.exe -d distro": the bootstrap script is appended as the last
	// argument ("env HOME=/tmp/r sh -c" runs a local "remote"); empty: the target's own transport
	std::vector<std::string> transport;
	std::string version = remote::version();
	bool control_master = false; // ssh ControlMaster=auto with its socket in control_dir
	fs::path control_dir;
	// the server binary for a platform ("linux-x86_64"); `looked` gets the paths tried
	std::function<fs::path(const std::string& platform, std::vector<std::string>& looked)> find_binary;
	// keep the host's terminals N minutes after the transport went away (a persistent server; 0: off)
	int keep_minutes = 0;
	// the ssh program ("ssh"; Windows: System32\OpenSSH\ssh.exe when it is there) and extra arguments
	std::string ssh = default_ssh();
	// where the server is installed on the host ("" ~/.custom-editor-server)
	std::string server_dir;
	std::vector<std::string> ssh_args;
	// a container target: the docker CLI (on the docker's host), the user and environment of the server
	std::string docker = "docker";
	std::string container_user;
	std::vector<std::string> container_env;
	std::chrono::milliseconds connect_timeout{ 30000 }, install_timeout{ 600000 };
	int max_reconnects = 8;
	std::chrono::milliseconds first_backoff{ 1000 }, max_backoff{ 30000 };

	// CUSTOM_EDITOR_REMOTE_TRANSPORT and CUSTOM_EDITOR_REMOTE_BINARIES applied
	static ConnectOptions from_environment();
	// "ssh", or Windows' own OpenSSH client (%SystemRoot%\System32\OpenSSH\ssh.exe) when PATH may not have it
	static std::string default_ssh();
};

// the server binary for a platform: $CUSTOM_EDITOR_REMOTE_BINARIES/<p>/custom_editor, <exe dir>/remote/<p>/...,
// the .app's Resources/remote/<p>/..., a build tree's dist/remote/<p>/..., this executable for the local platform
fs::path locate_server_binary(const std::string& platform, std::vector<std::string>& looked);
// "env HOME=/x sh -c" -> argv (quotes " and ' group words)
std::vector<std::string> split_command(std::string_view text);

class Connection : public std::enable_shared_from_this<Connection> {
public:
	enum class State { Disconnected, Connecting, Installing, Connected, Reconnecting, Error };
	static const char* state_name(State state);

	static std::shared_ptr<Connection> create(Target target, ConnectOptions options = ConnectOptions::from_environment());
	~Connection();
	Connection(const Connection&) = delete;
	Connection& operator=(const Connection&) = delete;

	const Target& target() const { return target_; }
	// starts connecting in the background (no-op while connecting or connected)
	void connect();
	// closes the transport; pending requests fail; state Disconnected
	void disconnect();
	// connects again installing the server anew (a development build with the same version name)
	void reinstall();
	// reconnecting: the next attempt now instead of after its backoff
	void retry_now();

	State state() const;
	bool connected() const { return state() == State::Connected; }
	// what the state is about: the error, the attempt, "acme-dev (linux-x86_64, v0.4.0)"
	std::string detail() const;
	ServerInfo info() const;
	// how many times it connected (1 the first time; more after reconnects)
	int generation() const;
	// the round trip of a `ping` (worker threads only: it waits); nullopt when not connected / no answer
	std::optional<std::chrono::milliseconds> ping(std::chrono::milliseconds timeout = std::chrono::milliseconds(5000));

	// state changes (any thread); returns a token for remove_listener
	int add_listener(std::function<void(State state, const std::string& detail)> listener);
	void remove_listener(int token);

	// ---- the protocol (see Channel); DISCONNECTED at once when not connected ----
	uint64_t request(const std::string& method, Json params, std::string body, Channel::Done done, Channel::Progress progress = {});
	Reply call(const std::string& method, Json params, std::string body = {}, std::chrono::milliseconds timeout = std::chrono::milliseconds(30000));
	void cancel(uint64_t id);
	bool notify(const std::string& method, Json params, std::string_view body = {});
	void set_stream(uint64_t stream, Channel::StreamFn fn);
	void drop_stream(uint64_t stream);
	// notifications of every channel this connection has (kept across reconnects)
	void on_notification(Channel::NotifyFn fn);

	// exposed for the tests and the docs
	static std::string bootstrap_script(std::string_view version, bool force, int keep_minutes = 0, std::string_view server_dir = {});
	// [remote] server_dir as the bootstrap's shell word: "~/x" -> "$HOME/x"; "" or one with quotes /
	// shell syntax -> "$HOME/.custom-editor-server"
	static std::string server_dir_expr(std::string_view dir);
	std::vector<std::string> transport_argv(bool force) const;
	// tests: the transport dies as a dropped network would make it (a reconnect follows)
	void drop_transport_for_test();

private:
	struct Attempt;
	enum class Outcome { Ok, Reinstall, Failed, Fatal, Stopped };

	Connection(Target target, ConnectOptions options);
	void run();
	Outcome attempt(bool force, std::string& error);
	void set_state(State state, std::string detail);
	std::shared_ptr<Channel> channel() const;
	bool wait_or_stop(std::chrono::milliseconds delay);

	Target target_;
	ConnectOptions options_;
	mutable std::mutex mutex_;
	std::condition_variable cv_;
	State state_ = State::Disconnected;
	std::string detail_;
	ServerInfo info_;
	int generation_ = 0;
	bool stop_ = false;
	bool force_next_ = false; // the next attempt reinstalls
	bool retry_ = false;      // retry_now(): the backoff wait ends
	std::shared_ptr<Attempt> live_; // the attempt whose channel is in use
	std::thread worker_;
	std::vector<std::pair<int, std::function<void(State, const std::string&)>>> listeners_;
	int next_listener_ = 0;
	Channel::NotifyFn on_notification_;
};

} // namespace ed::remote
