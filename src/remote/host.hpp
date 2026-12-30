// Where file and process operations run (docs/remote.md, "Host interface"): LocalHost does them
// in this process, RemoteHost sends them to the target's server. Every call is asynchronous: the
// callback runs on a worker or transport thread (never on the caller's stack for remote calls
// that reached the network; a request refused at once — not connected — may call back right
// away), so the UI thread never waits; UI code posts the result with post_ui.
//
// Paths given to a Host are its own absolute paths ('/' separators): a remote POSIX path for a
// RemoteHost ("/home/alice/acme/main.c", not the ssh:// URI), a local path for the LocalHost.
// host_for() picks the Host of an editor path (a URI or a local path) and gives the path to use.
#pragma once

#include "core/json.hpp"
#include "features/text_search.hpp"
#include "remote/fs_ops.hpp"
#include "remote/net.hpp"
#include "remote/target.hpp"
#include "workspace/file_index.hpp"

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace ed::remote {

namespace fs = std::filesystem;

class Connection;

template <class T>
struct Result {
	T value{};
	std::optional<Error> error;
	bool ok() const { return !error.has_value(); }
	static Result failure(Error e) { return { {}, std::move(e) }; }
};

struct FileData {
	std::string data;
	FileStat stat;
};

struct IndexRoot {
	std::string path;       // the host's absolute path
	std::string prefix;     // as file_index::ScanRoot
	int root = 0;
	std::string root_entry;
	int base_depth = 0;
	bool no_links = false;
};

struct SearchQuery {
	std::string root; // the host's absolute path; hits are relative to it
	std::string query;
	SearchOptions options;
	std::string include, exclude; // GlobList texts
	size_t max_hits = 20000;
	uint64_t max_file_size = 0;
	bool no_links = false; // as text_search::TreeQuery
	std::unordered_map<std::string, std::string> overrides; // relative path -> text (modified documents)
};

struct SearchSummary {
	size_t files = 0, hits = 0;
	bool limited = false;
};

struct ExecResult {
	int code = -1;
	std::string out, err;
};

struct SpawnSpec {
	std::vector<std::string> argv; // empty with pty: the user's login shell
	std::string cwd;               // the host's path ("~": home)
	std::vector<std::string> env;  // "NAME=value"
	bool pty = false;
	int rows = 24, cols = 80;
	bool stderr_apart = false; // not a pty: stderr to on_stderr instead of mixed into on_output
	// a pty that outlives the connection (a persistent server, docs/remote.md "Persistent
	// terminals"): kept on the host when the transport drops, attached again after the reconnect
	bool persist = false;
};

// a terminal a persistent server keeps on the host (proc/sessions)
struct TerminalSession {
	std::string session, command, cwd;
	bool attached = false, exited = false;
	int64_t started = 0;  // seconds since the epoch
	double idle = 0;      // seconds detached
};

struct SpawnCallbacks {
	std::function<void(std::string_view data)> on_output; // the process's output (stdout + stderr)
	std::function<void(int code)> on_exit;                // once, after the last output (-1: unknown / failed to start)
	std::function<void(const Error& error)> on_error;     // it could not start, or the connection went away
	std::function<void(std::string_view data)> on_stderr; // with SpawnSpec::stderr_apart
};

// a long request that can be stopped (index, search)
class Op {
public:
	virtual ~Op() = default;
	virtual void cancel() = 0;
};

// a running process of spawn()
class ProcessHandle {
public:
	virtual ~ProcessHandle() = default;
	virtual bool write(std::string_view data) = 0;
	virtual void resize(int rows, int cols) = 0;
	virtual void kill() = 0;
	// the output was consumed (drawn): lets more come (a RemoteHost's flow control)
	virtual void consumed(size_t bytes) { (void)bytes; }
	// a TCP connection of connect_tcp(): nothing more will be written (half close)
	virtual void close_input() {}
};

class Host {
public:
	virtual ~Host() = default;
	virtual bool remote() const = 0;
	virtual Target target() const = 0;
	virtual bool connected() const = 0;
	// the remote home ("/home/alice"); the local home for the LocalHost
	virtual std::string home() const = 0;
	// the editor's server executable on that host (a RemoteHost: `odin-editor --mcp` there); "" locally
	virtual std::string server_executable() const { return {}; }

	virtual void stat(const std::string& path, std::function<void(Result<FileStat>)> done) = 0;
	virtual void list(const std::string& path, std::function<void(Result<std::vector<DirEntry>>)> done) = 0;
	virtual void read(const std::string& path, std::function<void(Result<FileData>)> done) = 0;
	// at most `length` bytes from `offset` (one request; the stat is the whole file's)
	virtual void read_range(const std::string& path, uint64_t offset, size_t length, std::function<void(Result<FileData>)> done) {
		read(path, [offset, length, done = std::move(done)](Result<FileData> r) {
			if (r.ok()) r.value.data = offset < r.value.data.size() ? r.value.data.substr(static_cast<size_t>(offset), length) : std::string();
			done(std::move(r));
		});
	}
	// atomic; `expect`: CONFLICT when the file is no longer the one that was read
	virtual void write(const std::string& path, std::string data, std::optional<FileStat> expect, std::function<void(Result<FileStat>)> done) = 0;
	virtual void rename(const std::string& from, const std::string& to, bool overwrite, std::function<void(Result<bool>)> done) = 0;
	virtual void remove(const std::string& path, bool recursive, std::function<void(Result<bool>)> done) = 0;
	virtual void mkdir(const std::string& path, bool parents, std::function<void(Result<bool>)> done) = 0;

	// pushed changes under `path` (no polling); 0 when it cannot be watched. Survives reconnects.
	virtual uint64_t watch(const std::string& path, bool recursive, std::function<void(std::vector<Change>&&)> on_changes) = 0;
	virtual void unwatch(uint64_t id) = 0;

	virtual std::shared_ptr<Op> index(std::vector<IndexRoot> roots, size_t max, std::function<void(std::vector<IndexEntry>&&)> on_batch,
		std::function<void(Result<size_t>)> done) = 0;
	virtual std::shared_ptr<Op> search(SearchQuery query, std::function<void(std::vector<text_search::FileHits>&&)> on_batch,
		std::function<void(Result<SearchSummary>)> done) = 0;

	// runs to completion (git status, a CLI)
	virtual void exec(std::vector<std::string> argv, std::string cwd, std::vector<std::string> env, std::string input,
		std::function<void(Result<ExecResult>)> done) = 0;
	// a long-running process, with a pseudo-terminal when spec.pty (terminals)
	virtual std::shared_ptr<ProcessHandle> spawn(SpawnSpec spec, SpawnCallbacks callbacks) = 0;
	// a terminal the host kept (persistent server): attached again, what it printed replayed first
	// (its scrollback, up to 256 KiB); null when the host keeps none
	virtual std::shared_ptr<ProcessHandle> attach(std::string session, int rows, int cols, SpawnCallbacks callbacks) {
		(void)session, (void)rows, (void)cols, (void)callbacks;
		return nullptr;
	}
	// the terminals the host keeps
	virtual void terminal_sessions(std::function<void(Result<std::vector<TerminalSession>>)> done) { done({ {}, std::nullopt }); }
	// the round trip to the host (ping), worker threads only; -1 when it does not answer
	virtual int latency_ms() { return 0; }
	// a request of the protocol (the routines service's daemon/*: remote/remote_routines); the
	// LocalHost has none (UNSUPPORTED)
	virtual void request(const std::string& method, Json params, std::function<void(Result<Json>)> done) {
		(void)method, (void)params;
		done(Result<Json>::failure({ "UNSUPPORTED", "not a remote host" }));
	}

	// port forwarding (phase 3): a TCP connection to `host`:`port` as that machine sees it, as a
	// "process" whose output is what the peer sends (on_exit(0) when it closed, on_error when it
	// cannot connect), write() what goes to it, close_input() its half close, kill() its close
	virtual std::shared_ptr<ProcessHandle> connect_tcp(std::string host, int port, SpawnCallbacks callbacks) = 0;
	// the TCP ports listening on that machine (with their process when it is the user's)
	virtual void ports(std::function<void(Result<std::vector<net::ListeningPort>>)> done) = 0;
};

// this machine
std::shared_ptr<Host> local_host();
// the Host of a connection
std::shared_ptr<Host> make_remote_host(std::shared_ptr<Connection> connection);

// Requests of helpers that run on a remote and call the editor (the MCP server `odin-editor --mcp`
// that a Claude on the remote starts): the server forwards them over the connection (ipc/call);
// `handler` answers on any thread with the IPC response ({"result": ...} or {"error": ...}).
using IpcHandler = std::function<void(const Target& target, const Json& request, std::function<void(Json response)> reply)>;
void set_ipc_handler(IpcHandler handler);

// ---- which Host a path belongs to ----
void register_host(const std::shared_ptr<Host>& host);   // a remote one, by its target key
void unregister_host(const std::string& key);
std::shared_ptr<Host> host_by_key(const std::string& key);
struct Located {
	std::shared_ptr<Host> host; // null: a remote path whose target is not connected (registered)
	std::string path;           // the path on that host
};
// a URI -> its target's RemoteHost and remote path; anything else -> the LocalHost and the path
Located host_for(const fs::path& editor_path);

} // namespace ed::remote
