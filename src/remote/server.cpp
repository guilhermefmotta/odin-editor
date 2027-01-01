#include "remote/server.hpp"
#include "core/log.hpp"
#include "core/brand.hpp"

#include "core/files.hpp"
#include "core/ipc.hpp"
#include "core/process.hpp"
#include "features/text_search.hpp"
#include "remote/fs_ops.hpp"
#include "remote/net.hpp"
#include "remote/protocol.hpp"
#include "remote/target.hpp"
#include "remote/tree_watcher.hpp"
#include "remote/work_pool.hpp"
#include "terminal/pty.hpp"
#include "workspace/file_index.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <random>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <deque>
#include <format>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <process.h>
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace ed::remote {

namespace {

namespace fs = std::filesystem;

using WriteFn = std::function<bool(std::string_view)>;

long current_pid() {
#ifdef _WIN32
	return static_cast<long>(_getpid());
#else
	return static_cast<long>(::getpid());
#endif
}

std::string host_name() {
#ifdef _WIN32
	char name[256] = {};
	DWORD size = sizeof(name);
	return GetComputerNameA(name, &size) ? std::string(name) : std::string();
#else
	char name[256] = {};
	return ::gethostname(name, sizeof(name) - 1) == 0 ? std::string(name) : std::string();
#endif
}

std::string user_name() {
	for (const char* var : { "USER", "LOGNAME", "USERNAME" })
		if (const char* v = std::getenv(var); v && *v) return v;
	return {};
}

std::vector<std::string> strings_of(const Json& array) {
	std::vector<std::string> out;
	for (const Json& item : array.items())
		if (item.is_string()) out.push_back(item.as_string());
	return out;
}

// {"NAME": "value"} or ["NAME=value"] -> "NAME=value" list
std::vector<std::string> env_of(const Json& env) {
	std::vector<std::string> out;
	if (env.is_array()) return strings_of(env);
	for (const auto& [name, value] : env.members()) out.push_back(name + "=" + value.as_string());
	return out;
}

// A process of proc/spawn: its output goes out on a stream within a credit window.
struct Stream {
	uint64_t id = 0;
	std::unique_ptr<Pty> pty;
	std::unique_ptr<Process> process;
	net::socket_t socket = net::invalid_socket(); // net/connect: a TCP connection of this machine
	std::mutex mutex;
	std::condition_variable cv;
	int64_t credit = static_cast<int64_t>(kStreamWindow);
	bool quit = false;
	std::deque<std::string> input; // proc/write, written by the writer thread
	std::thread reader, writer;
	std::atomic<bool> ended{ false };

	// waits for room in the window: how many bytes may go now (at most `most`), 0 when the stream is being
	// closed. A read never asks for more than that, so the bytes in flight stay within the window.
	size_t wait_credit(size_t most = kStreamChunk) {
		std::unique_lock lock(mutex);
		cv.wait(lock, [this] { return quit || credit > 0; });
		return quit ? 0 : std::min(most, static_cast<size_t>(credit));
	}
	void spend(size_t bytes) {
		std::lock_guard lock(mutex);
		credit -= static_cast<int64_t>(bytes);
	}
	void stop() {
		{
			std::lock_guard lock(mutex);
			quit = true;
		}
		cv.notify_all();
		if (pty) pty->hang_up();
		if (process) process->terminate();
		if (socket != net::invalid_socket()) net::shutdown_both(socket);
	}
	~Stream() {
		stop();
		if (reader.joinable() && reader.get_id() != std::this_thread::get_id()) reader.join();
		if (writer.joinable()) writer.join();
		pty.reset();
		process.reset(); // joins its reader (which no longer waits: quit)
		if (reader.joinable()) reader.detach();
		net::close_socket(socket);
	}
};

// ---------------------------------------------------------------------------
//  A persistent server (docs/remote.md, "Persistent terminals"): `--remote-server --persist=N`
//  relays its stdio to a per-user server process (`--mux=<socket>`) that outlives the transport.
//  Its terminals (proc/spawn with persist) are kept N minutes when the client goes away, their
//  output in a ring; proc/attach takes one again with what it printed since.
// ---------------------------------------------------------------------------

class Server;

std::atomic<DaemonHandler>& daemon_handler() {
	static std::atomic<DaemonHandler> handler{ nullptr };
	return handler;
}

struct PersistentPty {
	static constexpr size_t kRing = 256u << 10; // the scrollback kept for a reattach
	std::string session;
	std::string command, cwd;
	int64_t started = 0; // seconds since the epoch
	std::unique_ptr<Pty> pty;
	std::mutex mutex;
	std::condition_variable cv;
	std::string ring;      // the last kRing bytes of output
	uint64_t produced = 0; // every byte of output since it started
	// the client it talks to; none: detached (its output only kept)
	Server* owner = nullptr;
	std::function<void(const Json&, std::string_view)> send;
	uint64_t stream = 0;
	int64_t credit = 0;
	bool quit = false, exited = false;
	std::chrono::steady_clock::time_point detached_at = std::chrono::steady_clock::now();
	std::deque<std::string> input;
	std::thread reader, writer;

	bool attached() const { return owner != nullptr; }
	void keep(std::string_view data) {
		ring.append(data);
		if (ring.size() > kRing) ring.erase(0, ring.size() - kRing);
		produced += data.size();
	}
	void stop() {
		{
			std::lock_guard lock(mutex);
			quit = true;
		}
		cv.notify_all();
		if (pty) pty->hang_up();
	}
	~PersistentPty() {
		stop();
		for (std::thread* t : { &reader, &writer }) {
			if (!t->joinable()) continue;
			if (t->get_id() == std::this_thread::get_id()) t->detach();
			else t->join();
		}
	}
};

// what a persistent server process shares between its clients
struct Mux {
	int keep_minutes = 0; // > 0: this process is the persistent server
	std::mutex mutex;
	std::map<std::string, std::shared_ptr<PersistentPty>> sessions;
	std::atomic<int> clients{ 0 };
	std::atomic<bool> stop{ false };

	std::shared_ptr<PersistentPty> find(const std::string& id) {
		std::lock_guard lock(mutex);
		auto it = sessions.find(id);
		return it == sessions.end() ? nullptr : it->second;
	}
	void forget(const std::string& id) {
		std::shared_ptr<PersistentPty> gone;
		std::lock_guard lock(mutex);
		if (auto it = sessions.find(id); it != sessions.end()) {
			gone = std::move(it->second);
			sessions.erase(it);
		}
	}
	// detached sessions older than the keep time: their programs are hung up
	void expire() {
		std::vector<std::shared_ptr<PersistentPty>> gone;
		const auto limit = std::chrono::minutes(keep_minutes);
		const auto now = std::chrono::steady_clock::now();
		{
			std::lock_guard lock(mutex);
			for (auto it = sessions.begin(); it != sessions.end();) {
				bool old = false;
				{
					std::lock_guard pty_lock(it->second->mutex);
					old = !it->second->attached() && now - it->second->detached_at > limit;
				}
				if (old) {
					gone.push_back(std::move(it->second));
					it = sessions.erase(it);
				} else {
					++it;
				}
			}
		}
		for (auto& g : gone) g->stop();
	}
	bool idle() {
		std::lock_guard lock(mutex);
		return clients == 0 && sessions.empty();
	}
};

Mux& mux() {
	static auto* m = new Mux; // never destroyed: client threads may outlive main's return
	return *m;
}

std::string random_id() {
	std::random_device rd;
	std::mt19937_64 gen((static_cast<uint64_t>(rd()) << 32) ^ rd() ^ static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count()));
	return std::format("{:016x}", gen());
}

// The editor bridge (docs/remote.md, "Editor bridge"): one IPC endpoint per server process whose
// requests go to the editor over the connection (ipc/call) and whose answers come back
// (ipc/reply). A persistent server has several clients over time: the one attached last answers.
class BridgeHub {
public:
	using Forward = std::function<void(const Json& request, ipc::Server::Reply reply)>;
	// the endpoint ("" when it cannot listen)
	std::string attach(Server* server, Forward forward) {
		std::lock_guard lock(mutex_);
		if (!started_) {
			started_ = true;
			std::string error;
			const std::string endpoint = ipc::endpoint_for_this_process();
			std::error_code ec;
			fs::create_directories(fs::path(endpoint).parent_path(), ec);
			if (server_.start(endpoint, [this](const Json& request, ipc::Server::Reply reply) { route(request, std::move(reply)); }, error)) {
				endpoint_ = endpoint;
				brand::set_env(ipc::kEndpointName, endpoint);
			} else {
				std::fprintf(stderr, "odin-editor --remote-server: no editor bridge (%s)\n", error.c_str());
				log::warn("no editor bridge (" + error + ")");
			}
		}
		clients_.emplace_back(server, std::move(forward));
		// the host's routines service finds "the editor" there (daemon/daemon_client's editor_call):
		// what it produces reaches this editor through the bridge while one is connected
		if (!endpoint_.empty()) {
			std::error_code ec;
			fs::create_directories(ipc::current_file().parent_path(), ec);
			files::write(ipc::current_file(), Json::object({ { "pid", static_cast<double>(current_pid()) }, { "endpoint", endpoint_ }, { "remote", true } }).dump());
		}
		return endpoint_;
	}
	void detach(Server* server) {
		std::lock_guard lock(mutex_);
		std::erase_if(clients_, [&](const auto& c) { return c.first == server; });
		if (clients_.empty() && !endpoint_.empty()) {
			// no editor connected: the service keeps what it produces in the host's inbox.json
			std::string text;
			if (files::read(ipc::current_file(), text))
				if (const auto j = Json::parse(text); j && (*j)["endpoint"].as_string() == endpoint_) {
					std::error_code ec;
					fs::remove(ipc::current_file(), ec);
				}
		}
	}

private:
	void route(const Json& request, ipc::Server::Reply reply) {
		std::lock_guard lock(mutex_);
		if (clients_.empty()) return reply(Json::object({ { "error", "no editor is connected to this host" } }));
		clients_.back().second(request, std::move(reply));
	}
	std::mutex mutex_;
	bool started_ = false;
	ipc::Server server_;
	std::string endpoint_;
	std::vector<std::pair<Server*, Forward>> clients_;
};

BridgeHub& bridge_hub() {
	static auto* hub = new BridgeHub;
	return *hub;
}

class Server {
public:
	explicit Server(WriteFn write) : write_(std::move(write)) {}
	~Server() {
		if (bridged_) bridge_hub().detach(this);
		stop_all();
		// calls of helpers that wait for this client: answered (it is gone)
		std::map<uint64_t, ipc::Server::Reply> calls;
		{
			std::lock_guard lock(mutex_);
			calls.swap(calls_);
		}
		for (auto& [id, reply] : calls)
			if (reply) reply(Json::object({ { "error", "the editor went away" } }));
	}

	// the editor bridge: requests of helpers on this machine forwarded to this client
	void start_bridge() {
		bridged_ = true;
		bridge_endpoint_ = bridge_hub().attach(this, [this](const Json& request, ipc::Server::Reply reply) {
			const uint64_t call = ++next_call_;
			{
				std::lock_guard lock(mutex_);
				calls_[call] = std::move(reply);
			}
			notify("ipc/call", Json::object({ { "call", static_cast<double>(call) }, { "message", request } })); // not "request": that names a progress
		});
	}

	bool exiting() const { return exit_; }

	void handle(Frame&& frame) {
		const Json& h = frame.header;
		const std::string& method = h["method"].as_string();
		if (method.empty()) return; // responses / stream data from the client: none expected
		const bool request = h.has("id");
		const double id = h["id"].as_number(-1);
		const Json& params = h["params"];
		if (!request) {
			notification(method, params, std::move(frame.body));
			return;
		}
		if (method == "initialize") return initialize(id, params);
		if (method == "ping") return reply(id, Json::object()); // the latency indicator: answered at once
		if (method == "shutdown") {
			reply(id, Json::object());
			// {"server": true}: a persistent server ends too, with the terminals it keeps
			if (params["server"].as_bool() && mux().keep_minutes > 0) mux().stop = true;
			exit_ = true;
			return;
		}
		auto cancelled = std::make_shared<std::atomic<bool>>(false);
		{
			std::lock_guard lock(mutex_);
			cancels_[id] = cancelled;
		}
		auto body = std::make_shared<std::string>(std::move(frame.body));
		auto task = [this, id, method, params, body, cancelled] {
			if (*cancelled) fail(id, { "CANCELLED", method + " cancelled" });
			else dispatch(id, method, params, *body, *cancelled);
			std::lock_guard lock(mutex_);
			cancels_.erase(id);
		};
		// what may take long has its own lane: a search never holds up a stat
		if (method == "search/text" || method == "fs/index" || method == "proc/exec" || method.starts_with("daemon/")) long_pool_.post(std::move(task));
		else pool_.post(std::move(task));
	}

	void stop_all() {
		{
			std::lock_guard lock(mutex_);
			for (auto& [id, flag] : cancels_) *flag = true;
		}
		std::unordered_map<uint64_t, std::shared_ptr<Stream>> streams;
		std::map<uint64_t, std::unique_ptr<TreeWatcher>> watches;
		{
			std::lock_guard lock(mutex_);
			streams.swap(streams_);
			watches.swap(watches_);
		}
		for (auto& [id, s] : streams) s->stop();
		streams.clear();
		watches.clear();
		// the persistent terminals stay, detached: another client attaches them again
		std::unordered_map<uint64_t, std::shared_ptr<PersistentPty>> kept;
		{
			std::lock_guard lock(mutex_);
			kept.swap(persistent_);
		}
		for (auto& [id, p] : kept) {
			std::lock_guard lock(p->mutex);
			if (p->owner != this) continue;
			p->owner = nullptr;
			p->send = nullptr;
			p->detached_at = std::chrono::steady_clock::now();
			p->cv.notify_all();
		}
	}

private:
	// ---- output ----------------------------------------------------------------------------
	void send(const Json& header, std::string_view body = {}) {
		const std::string frame = encode(header, body);
		std::lock_guard lock(write_mutex_);
		if (!broken_ && !write_(frame)) broken_ = true;
	}
	void reply(double id, Json result, std::string_view body = {}) {
		send(Json::object({ { "id", id }, { "result", std::move(result) } }), body);
	}
	void fail(double id, const Error& e) { send(Json::object({ { "id", id }, { "error", error_json(e) } })); }
	void notify(const char* method, Json params, std::string_view body = {}) {
		send(Json::object({ { "method", method }, { "params", std::move(params) } }), body);
	}

	// ---- requests --------------------------------------------------------------------------
	void initialize(double id, const Json&) {
		const std::string platform = local_platform_id();
		const size_t dash = platform.find('-');
		reply(id, Json::object({ { "protocol", kProtocolVersion }, { "version", version() }, { "os", platform.substr(0, dash) },
					  { "arch", dash == std::string::npos ? std::string() : platform.substr(dash + 1) },
					  { "home", files::generic(files::home()) }, { "user", user_name() }, { "hostname", host_name() },
					  { "pid", static_cast<double>(current_pid()) }, { "exe", files::generic(files::executable_path()) },
					  { "ipc", bridge_endpoint_ }, { "persist", mux().keep_minutes > 0 }, { "keep_minutes", mux().keep_minutes },
					  { "exe_size", static_cast<double>(exe_size()) } }));
	}

	void dispatch(double id, const std::string& method, const Json& p, const std::string& body, const std::atomic<bool>& cancelled) {
		Error error;
		const std::string path = fsops::expand(p["path"].as_string());
		if (method == "fs/stat") {
			const FileStat st = fsops::stat(path);
			Json r = stat_json(st);
			r.set("path", path);
			return reply(id, std::move(r));
		}
		if (method == "fs/list") {
			std::vector<DirEntry> entries;
			if (!fsops::list(path, entries, error)) return fail(id, error);
			Json list = Json::array();
			for (const DirEntry& e : entries)
				list.push(Json::array({ Json(e.name), Json(e.is_dir ? "d" : "f"), Json(static_cast<double>(e.size)), Json(std::to_string(e.mtime_ns)),
					Json(e.is_link) }));
			return reply(id, Json::object({ { "path", path }, { "entries", std::move(list) } }));
		}
		if (method == "fs/read") {
			std::string data;
			FileStat st;
			bool eof = false;
			if (!fsops::read(path, static_cast<uint64_t>(p["offset"].as_number()), static_cast<uint64_t>(p["length"].as_number()), data, st, eof, error))
				return fail(id, error);
			Json r = stat_json(st);
			r.set("eof", eof);
			return reply(id, std::move(r), data);
		}
		if (method == "fs/write") {
			std::optional<FileStat> expect;
			if (p["expect"].is_object()) {
				expect = stat_from(p["expect"]);
				expect->exists = true;
			}
			FileStat st;
			const bool final = p["final"].as_bool(true);
			if (!fsops::write_chunk(path, p["token"].as_string_or("w"), static_cast<uint64_t>(p["offset"].as_number()), body, final, expect,
					p["parents"].as_bool(), st, error))
				return fail(id, error);
			return reply(id, final ? stat_json(st) : Json::object());
		}
		if (method == "fs/rename") {
			if (!fsops::rename(fsops::expand(p["from"].as_string()), fsops::expand(p["to"].as_string()), p["overwrite"].as_bool(), error))
				return fail(id, error);
			return reply(id, Json::object());
		}
		if (method == "fs/remove") {
			if (!fsops::remove(path, p["recursive"].as_bool(), error)) return fail(id, error);
			return reply(id, Json::object());
		}
		if (method == "fs/mkdir") {
			if (!fsops::mkdir(path, p["parents"].as_bool(), error)) return fail(id, error);
			return reply(id, Json::object());
		}
		if (method == "fs/watch") return watch(id, path, p["recursive"].as_bool(true));
		if (method == "fs/unwatch") {
			std::unique_ptr<TreeWatcher> gone;
			{
				std::lock_guard lock(mutex_);
				auto it = watches_.find(static_cast<uint64_t>(p["watch"].as_number()));
				if (it != watches_.end()) {
					gone = std::move(it->second);
					watches_.erase(it);
				}
			}
			return reply(id, Json::object());
		}
		if (method == "fs/index") return index(id, p, cancelled);
		if (method == "search/text") return search(id, p, cancelled);
		if (method == "proc/exec") return exec(id, p, body, cancelled);
		if (method == "proc/spawn") {
			if (p["persist"].as_bool() && p["pty"].is_object() && mux().keep_minutes > 0) return spawn_persistent(id, p);
			return spawn(id, p);
		}
		if (method == "proc/attach") return attach(id, p);
		if (method.starts_with("daemon/")) {
			const DaemonHandler handler = daemon_handler().load();
			if (!handler) return fail(id, { "UNSUPPORTED", "this server has no routines service" });
			Error e;
			if (std::optional<Json> result = handler(method, p, e)) return reply(id, std::move(*result));
			return fail(id, e);
		}
		if (method == "proc/sessions") return sessions(id);
		if (method == "net/connect") return connect(id, p);
		if (method == "net/ports") {
			Json list = Json::array();
			for (const net::ListeningPort& lp : net::listening_ports())
				list.push(Json::object({ { "port", lp.port }, { "address", lp.address }, { "pid", static_cast<double>(lp.pid) }, { "process", lp.process } }));
			return reply(id, Json::object({ { "ports", std::move(list) } }));
		}
		fail(id, { "UNSUPPORTED", "unknown method " + method });
	}

	// net/connect (port forwarding, docs/remote.md): a TCP connection to a port of this machine,
	// carried on a stream like a process's output (the same credit window); net/write sends to it,
	// net/close (or proc/kill) closes it, its end is the stream's eof
	void connect(double id, const Json& p) {
		std::string error;
		const net::socket_t s = net::connect_tcp(p["host"].as_string_or("127.0.0.1"), p["port"].as_int(), error);
		if (s == net::invalid_socket()) return fail(id, { "ECONNREFUSED", error });
		auto stream = std::make_shared<Stream>();
		stream->id = ++next_stream_;
		stream->socket = s;
		{
			std::lock_guard lock(mutex_);
			streams_[stream->id] = stream;
		}
		reply(id, Json::object({ { "stream", static_cast<double>(stream->id) } }));
		Stream* raw = stream.get();
		stream->reader = std::thread([this, raw] {
			std::string buffer(kStreamChunk, '\0');
			for (;;) {
				const size_t room = raw->wait_credit(buffer.size());
				if (room == 0) break;
				const long n = net::recv_some(raw->socket, buffer.data(), room);
				if (n <= 0) break;
				raw->spend(static_cast<size_t>(n));
				send(Json::object({ { "stream", static_cast<double>(raw->id) } }), std::string_view(buffer.data(), static_cast<size_t>(n)));
			}
			if (raw->ended.exchange(true)) return;
			send(Json::object({ { "stream", static_cast<double>(raw->id) }, { "eof", true } }));
			const uint64_t sid = raw->id;
			pool_.post([this, sid] {
				std::shared_ptr<Stream> gone;
				std::lock_guard lock(mutex_);
				if (auto it = streams_.find(sid); it != streams_.end()) {
					gone = std::move(it->second);
					streams_.erase(it);
				}
			});
		});
		stream->writer = std::thread([raw] {
			for (;;) {
				std::string data;
				{
					std::unique_lock lock(raw->mutex);
					raw->cv.wait(lock, [raw] { return raw->quit || !raw->input.empty(); });
					if (raw->input.empty()) return;
					data = std::move(raw->input.front());
					raw->input.pop_front();
				}
				// an empty write: the client's side closed (half close: what is in flight still comes back)
				if (data.empty()) {
					net::shutdown_write(raw->socket);
					continue;
				}
				if (!net::send_all(raw->socket, data)) {
					net::shutdown_both(raw->socket);
					return;
				}
			}
		});
	}

	void watch(double id, const std::string& path, bool recursive) {
		const uint64_t watch_id = ++next_watch_;
		auto watcher = std::make_unique<TreeWatcher>();
		// a repository's .git (its index, HEAD, refs: git's own changes, phase 2) is watched for
		// what it is; elsewhere the index's skipped folders stay out
		const std::string g = files::generic(fs::path(path));
		const bool in_git = g.ends_with("/.git") || g.find("/.git/") != std::string::npos;
		const bool ok = watcher->start(path, recursive, in_git ? nullptr : &file_index::skipped_dir, [this, watch_id](std::vector<Change>&& changes) {
			Json list = Json::array();
			for (const Change& c : changes) list.push(Json::object({ { "path", c.path }, { "type", change_type_name(c.type) } }));
			notify("fs/changed", Json::object({ { "watch", static_cast<double>(watch_id) }, { "changes", std::move(list) } }));
		});
		if (!ok) return fail(id, { "UNSUPPORTED", "cannot watch " + path });
		{
			std::lock_guard lock(mutex_);
			watches_[watch_id] = std::move(watcher);
		}
		reply(id, Json::object({ { "watch", static_cast<double>(watch_id) } }));
	}

	void index(double id, const Json& p, const std::atomic<bool>& cancelled) {
		std::vector<file_index::ScanRoot> roots;
		for (const Json& r : p["roots"].items()) {
			file_index::ScanRoot root;
			root.path = fs::path(fsops::expand(r["path"].as_string()));
			root.prefix = r["prefix"].as_string();
			root.root = r["root"].as_int();
			root.root_entry = r["root_entry"].as_string();
			root.base_depth = r["base_depth"].as_int();
			root.no_links = r["no_links"].as_bool();
			roots.push_back(std::move(root));
		}
		const size_t max = static_cast<size_t>(p["max"].as_number(300000));
		const size_t count = file_index::scan(roots, max, &file_index::skipped_dir, [&](std::vector<IndexEntry>&& batch) {
			if (cancelled) return false;
			if (batch.empty()) return true;
			Json entries = Json::array();
			for (const IndexEntry& e : batch) entries.push(Json::array({ Json(e.path), Json(e.is_dir ? 1 : 0), Json(e.depth), Json(e.root) }));
			notify("fs/index.batch", Json::object({ { "request", id }, { "entries", std::move(entries) } }));
			return true;
		});
		if (cancelled) return fail(id, { "CANCELLED", "fs/index cancelled" });
		reply(id, Json::object({ { "count", static_cast<double>(count) } }));
	}

	void search(double id, const Json& p, const std::atomic<bool>& cancelled) {
		text_search::TreeQuery q;
		q.root = fs::path(fsops::expand(p["root"].as_string()));
		SearchOptions options;
		options.match_case = p["match_case"].as_bool();
		options.whole_word = p["whole_word"].as_bool();
		options.regex = p["regex"].as_bool();
		q.matcher = Matcher(p["query"].as_string(), options);
		if (!q.matcher.valid()) return fail(id, { "BADREQ", q.matcher.bad_regex() ? "bad regular expression" : "empty query" });
		q.include = GlobList(p["include"].as_string());
		q.exclude = GlobList(p["exclude"].as_string());
		q.max_hits = static_cast<size_t>(p["max_hits"].as_number(20000));
		q.max_file_size = static_cast<std::uintmax_t>(p["max_file_size"].as_number());
		q.no_links = p["no_links"].as_bool();
		for (const auto& [rel, text] : p["overrides"].members()) q.overrides.emplace(rel, text.as_string());
		q.skip_dir = &file_index::skipped_dir;
		const text_search::TreeSummary summary = text_search::search_tree(q, cancelled, [&](std::vector<text_search::FileHits>&& batch) {
			Json files_json = Json::array();
			for (const auto& f : batch) {
				Json hits = Json::array();
				for (const auto& h : f.hits) hits.push(Json::array({ Json(h.line), Json(h.column), Json(h.length), Json(h.preview) }));
				files_json.push(Json::object({ { "path", f.path }, { "hits", std::move(hits) } }));
			}
			notify("search/result", Json::object({ { "request", id }, { "files", std::move(files_json) } }));
		});
		if (summary.cancelled) return fail(id, { "CANCELLED", "search cancelled" });
		reply(id, Json::object({ { "files", static_cast<double>(summary.files) }, { "hits", static_cast<double>(summary.hits) },
					  { "limited", summary.limited } }));
	}

	void exec(double id, const Json& p, const std::string& input, const std::atomic<bool>& cancelled) {
		std::vector<std::string> argv = strings_of(p["argv"]);
		if (argv.empty()) return fail(id, { "BADREQ", "proc/exec: no argv" });
		const std::vector<std::string> env = env_of(p["env"]);
#ifndef _WIN32
		if (!env.empty()) { // Process::run inherits the environment: env(1) adds to it
			std::vector<std::string> with = { "env" };
			with.insert(with.end(), env.begin(), env.end());
			with.insert(with.end(), argv.begin(), argv.end());
			argv = std::move(with);
		}
#endif
		const std::string cwd = fsops::expand(p["cwd"].as_string_or("~"));
		const ProcessResult r = Process::run(argv, fs::path(cwd), input);
		if (!r.started) return fail(id, { "ENOENT", "cannot run " + argv.front() });
		// the output as bodies of progress frames (no JSON escaping, no 16 MiB frame limit: a
		// big `git log` / `git diff` streams), then the exit code
		for (int fd : { 1, 2 }) {
			std::string_view rest = fd == 1 ? std::string_view(r.out) : std::string_view(r.err);
			while (!rest.empty()) {
				if (cancelled) return fail(id, { "CANCELLED", "proc/exec cancelled" });
				const size_t n = std::min(rest.size(), kExecChunk);
				notify("proc/exec.out", Json::object({ { "request", id }, { "fd", fd } }), rest.substr(0, n));
				rest.remove_prefix(n);
			}
		}
		reply(id, Json::object({ { "code", r.exit_code } }));
	}

	void spawn(double id, const Json& p) {
		auto stream = std::make_shared<Stream>();
		stream->id = ++next_stream_;
		std::vector<std::string> argv = strings_of(p["argv"]);
		const std::vector<std::string> env = env_of(p["env"]);
		const std::string cwd = fsops::expand(p["cwd"].as_string_or("~"));
		const bool use_pty = p["pty"].is_object();
		if (use_pty) {
			if (argv.empty()) argv = Pty::default_shell();
			std::vector<std::string> full_env = { "TERM=xterm-256color", "COLORTERM=truecolor" };
			full_env.insert(full_env.end(), env.begin(), env.end());
			stream->pty = Pty::spawn(argv, fs::path(cwd), full_env, std::max(2, p["pty"]["rows"].as_int(24)), std::max(2, p["pty"]["cols"].as_int(80)));
			if (!stream->pty) return fail(id, { "ENOENT", "cannot start " + (argv.empty() ? std::string("a shell") : argv.front()) });
		} else if (argv.empty()) {
			return fail(id, { "BADREQ", "proc/spawn: no argv" });
		}
		{
			std::lock_guard lock(mutex_);
			streams_[stream->id] = stream;
		}
		// the answer first: the client knows the stream before its first bytes
		reply(id, Json::object({ { "stream", static_cast<double>(stream->id) } }));
		std::weak_ptr<Stream> weak = stream;
		auto finish = [this, weak](int code) {
			auto s = weak.lock();
			if (!s || s->ended.exchange(true)) return;
			send(Json::object({ { "stream", static_cast<double>(s->id) }, { "eof", true } }));
			notify("proc/exit", Json::object({ { "stream", static_cast<double>(s->id) }, { "code", code } }));
			// not from its own thread: the stream's threads are joined when it goes
			const uint64_t sid = s->id;
			pool_.post([this, sid] {
				std::shared_ptr<Stream> gone;
				std::lock_guard lock(mutex_);
				if (auto it = streams_.find(sid); it != streams_.end()) {
					gone = std::move(it->second);
					streams_.erase(it);
				}
			});
		};
		if (use_pty) {
			Stream* raw = stream.get();
			stream->reader = std::thread([this, raw, finish] {
				std::string buffer(kStreamChunk, '\0');
				for (;;) {
					const size_t room = raw->wait_credit(buffer.size());
					if (room == 0) break;
					const Pty::ReadResult r = raw->pty->read(buffer.data(), room, 1000);
					if (r.bytes > 0) {
						raw->spend(r.bytes);
						send(Json::object({ { "stream", static_cast<double>(raw->id) } }), std::string_view(buffer.data(), r.bytes));
					}
					if (r.eof) break;
				}
				finish(-1); // a pty does not report the exit code
			});
		} else {
			Stream* raw = stream.get();
			auto out = [this, raw](std::string_view chunk) {
				while (!chunk.empty()) {
					const size_t n = raw->wait_credit(chunk.size());
					if (n == 0) return;
					raw->spend(n);
					send(Json::object({ { "stream", static_cast<double>(raw->id) } }), chunk.substr(0, n));
					chunk.remove_prefix(n);
				}
			};
			// stderr apart (a protocol on stdout: Claude Code's stream-json): small, outside the window
			if (p["stderr"].as_bool()) {
				const double sid = static_cast<double>(raw->id);
				stream->process = Process::spawn(argv, fs::path(cwd), out, finish, env, [this, sid](std::string_view chunk) {
					notify("proc/stderr", Json::object({ { "stream", sid } }), chunk);
				});
			} else {
				stream->process = Process::spawn_tree(argv, fs::path(cwd), out, finish, env);
			}
			if (!stream->process) {
				finish(127);
				return;
			}
		}
		Stream* raw = stream.get();
		stream->writer = std::thread([raw] {
			for (;;) {
				std::string data;
				{
					std::unique_lock lock(raw->mutex);
					raw->cv.wait(lock, [raw] { return raw->quit || !raw->input.empty(); });
					if (raw->input.empty()) return;
					data = std::move(raw->input.front());
					raw->input.pop_front();
				}
				const bool ok = raw->pty ? raw->pty->write(data) : raw->process->write(data);
				if (!ok) return;
			}
		});
	}

	static uint64_t exe_size() {
		std::error_code ec;
		const auto size = fs::file_size(files::executable_path(), ec);
		return ec ? 0 : static_cast<uint64_t>(size);
	}

	// ---- persistent terminals --------------------------------------------------------------
	void spawn_persistent(double id, const Json& p) {
		std::vector<std::string> argv = strings_of(p["argv"]);
		const std::vector<std::string> env = env_of(p["env"]);
		const std::string cwd = fsops::expand(p["cwd"].as_string_or("~"));
		if (argv.empty()) argv = Pty::default_shell();
		std::vector<std::string> full_env = { "TERM=xterm-256color", "COLORTERM=truecolor" };
		full_env.insert(full_env.end(), env.begin(), env.end());
		auto pp = std::make_shared<PersistentPty>();
		pp->pty = Pty::spawn(argv, fs::path(cwd), full_env, std::max(2, p["pty"]["rows"].as_int(24)), std::max(2, p["pty"]["cols"].as_int(80)));
		if (!pp->pty) return fail(id, { "ENOENT", "cannot start " + (argv.empty() ? std::string("a shell") : argv.front()) });
		pp->session = random_id();
		pp->command = argv.empty() ? std::string() : argv.front();
		pp->cwd = cwd;
		pp->started = static_cast<int64_t>(std::time(nullptr));
		{
			std::lock_guard lock(mux().mutex);
			mux().sessions[pp->session] = pp;
		}
		PersistentPty* raw = pp.get();
		const std::string session = pp->session;
		pp->reader = std::thread([raw, session] {
			std::string buffer(kStreamChunk, '\0');
			for (;;) {
				size_t room = buffer.size();
				{
					std::unique_lock lock(raw->mutex);
					// detached: read on (into the ring) so the program never blocks on its output
					raw->cv.wait(lock, [raw] { return raw->quit || !raw->attached() || raw->credit > 0; });
					if (raw->quit) break;
					// attached: no more than the window has room for
					if (raw->attached()) room = std::min(room, static_cast<size_t>(std::max<int64_t>(raw->credit, 1)));
				}
				const Pty::ReadResult r = raw->pty->read(buffer.data(), room, 1000);
				if (r.bytes > 0) {
					std::lock_guard lock(raw->mutex);
					raw->keep(std::string_view(buffer.data(), r.bytes));
					if (raw->send) {
						raw->credit -= static_cast<int64_t>(r.bytes);
						raw->send(Json::object({ { "stream", static_cast<double>(raw->stream) } }), std::string_view(buffer.data(), r.bytes));
					}
				}
				if (r.eof) break;
			}
			bool told = false;
			{
				std::lock_guard lock(raw->mutex);
				raw->exited = true;
				if (raw->send) {
					raw->send(Json::object({ { "stream", static_cast<double>(raw->stream) }, { "eof", true } }), {});
					raw->send(Json::object({ { "method", "proc/exit" }, { "params", Json::object({ { "stream", static_cast<double>(raw->stream) }, { "code", -1 } }) } }), {});
					told = true;
				}
			}
			// its client saw the end: nothing to keep (a detached one stays for a reattach to see it)
			if (told) mux().forget(session);
		});
		pp->writer = std::thread([raw] {
			for (;;) {
				std::string data;
				{
					std::unique_lock lock(raw->mutex);
					raw->cv.wait(lock, [raw] { return raw->quit || !raw->input.empty(); });
					if (raw->input.empty()) return;
					data = std::move(raw->input.front());
					raw->input.pop_front();
				}
				if (!raw->pty->write(data)) return;
			}
		});
		const uint64_t sid = ++next_stream_;
		reply(id, Json::object({ { "stream", static_cast<double>(sid) }, { "session", session } }));
		bind(pp, sid, 0); // a new shell: all it printed so far
	}

	// the session becomes this client's stream `sid`; what it printed after `since` is sent first
	void bind(const std::shared_ptr<PersistentPty>& pp, uint64_t sid, uint64_t since) {
		{
			std::lock_guard lock(mutex_);
			persistent_[sid] = pp;
		}
		bool ended = false;
		{
			std::lock_guard lock(pp->mutex);
			pp->owner = this;
			pp->stream = sid;
			pp->credit = static_cast<int64_t>(kStreamWindow);
			pp->send = [this](const Json& header, std::string_view body) { send(header, body); };
			const uint64_t first = pp->produced - pp->ring.size();
			std::string_view replay(pp->ring);
			if (since > first && since <= pp->produced) replay.remove_prefix(static_cast<size_t>(since - first));
			while (!replay.empty()) {
				const size_t n = std::min(replay.size(), kStreamChunk);
				send(Json::object({ { "stream", static_cast<double>(sid) } }), replay.substr(0, n));
				replay.remove_prefix(n);
			}
			if (pp->exited) {
				send(Json::object({ { "stream", static_cast<double>(sid) }, { "eof", true } }));
				notify("proc/exit", Json::object({ { "stream", static_cast<double>(sid) }, { "code", -1 } }));
				pp->owner = nullptr;
				pp->send = nullptr;
				ended = true;
			}
		}
		pp->cv.notify_all();
		if (ended) mux().forget(pp->session);
	}

	// proc/attach {session, since?, rows?, cols?} -> {stream, produced}: a kept terminal again
	void attach(double id, const Json& p) {
		std::shared_ptr<PersistentPty> pp = mux().find(p["session"].as_string());
		if (!pp) return fail(id, { "ENOENT", "no terminal " + p["session"].as_string() + " on this host (it ended or was kept too long)" });
		{
			// another client still holds it (its transport has not ended yet): it is this one's now
			std::lock_guard lock(pp->mutex);
			if (pp->owner && pp->owner != this) {
				pp->owner = nullptr;
				pp->send = nullptr;
			}
		}
		if (p["rows"].as_int() > 1 && pp->pty) pp->pty->resize(p["rows"].as_int(), std::max(2, p["cols"].as_int(80)));
		const uint64_t sid = ++next_stream_;
		uint64_t produced = 0;
		{
			std::lock_guard lock(pp->mutex);
			produced = pp->produced;
		}
		reply(id, Json::object({ { "stream", static_cast<double>(sid) }, { "session", pp->session }, { "produced", static_cast<double>(produced) } }));
		bind(pp, sid, static_cast<uint64_t>(p["since"].as_number(0)));
	}

	// proc/sessions {} -> {sessions: [{session, command, cwd, attached, exited, started, idle}]}
	void sessions(double id) {
		Json list = Json::array();
		std::vector<std::shared_ptr<PersistentPty>> all;
		{
			std::lock_guard lock(mux().mutex);
			for (const auto& [sid, pp] : mux().sessions) all.push_back(pp);
		}
		const auto now = std::chrono::steady_clock::now();
		for (const auto& pp : all) {
			std::lock_guard lock(pp->mutex);
			list.push(Json::object({ { "session", pp->session }, { "command", pp->command }, { "cwd", pp->cwd }, { "attached", pp->attached() },
				{ "exited", pp->exited }, { "started", static_cast<double>(pp->started) },
				{ "idle", pp->attached() ? 0.0 : std::chrono::duration<double>(now - pp->detached_at).count() } }));
		}
		reply(id, Json::object({ { "sessions", std::move(list) }, { "keep_minutes", mux().keep_minutes } }));
	}

	std::shared_ptr<PersistentPty> persistent_of(const Json& p) {
		std::lock_guard lock(mutex_);
		auto it = persistent_.find(static_cast<uint64_t>(p["stream"].as_number()));
		return it == persistent_.end() ? nullptr : it->second;
	}

	std::shared_ptr<Stream> stream_of(const Json& p) {
		std::lock_guard lock(mutex_);
		auto it = streams_.find(static_cast<uint64_t>(p["stream"].as_number()));
		return it == streams_.end() ? nullptr : it->second;
	}

	// ---- notifications ---------------------------------------------------------------------
	void notification(const std::string& method, const Json& p, std::string body) {
		if (method == "$/cancel") {
			std::lock_guard lock(mutex_);
			if (auto it = cancels_.find(p["id"].as_number(-1)); it != cancels_.end()) *it->second = true;
		} else if (auto pp = (method == "stream/ack" || method == "proc/write" || method == "proc/resize" || method == "proc/kill") ? persistent_of(p) : nullptr) {
			if (method == "stream/ack") {
				{
					std::lock_guard lock(pp->mutex);
					pp->credit += static_cast<int64_t>(p["bytes"].as_number());
				}
				pp->cv.notify_all();
			} else if (method == "proc/write") {
				{
					std::lock_guard lock(pp->mutex);
					pp->input.push_back(std::move(body));
				}
				pp->cv.notify_all();
			} else if (method == "proc/resize") {
				if (pp->pty) pp->pty->resize(std::max(2, p["rows"].as_int(24)), std::max(2, p["cols"].as_int(80)));
			} else { // proc/kill: the user closed it: it is not kept
				if (pp->pty) pp->pty->hang_up();
			}
		} else if (method == "stream/ack") {
			if (auto s = stream_of(p)) {
				{
					std::lock_guard lock(s->mutex);
					s->credit += static_cast<int64_t>(p["bytes"].as_number());
				}
				s->cv.notify_all();
			}
		} else if (method == "net/close") {
			if (auto s = stream_of(p); s && s->socket != net::invalid_socket()) {
				{
					std::lock_guard lock(s->mutex);
					s->input.push_back(std::string()); // after what was written before it
				}
				s->cv.notify_all();
			}
		} else if (method == "proc/write" || method == "net/write") {
			if (method == "net/write" && body.empty()) return; // an empty one would be read as the close
			if (auto s = stream_of(p)) {
				{
					std::lock_guard lock(s->mutex);
					s->input.push_back(std::move(body));
				}
				s->cv.notify_all();
			}
		} else if (method == "ipc/reply") {
			ipc::Server::Reply reply;
			{
				std::lock_guard lock(mutex_);
				if (auto it = calls_.find(static_cast<uint64_t>(p["call"].as_number())); it != calls_.end()) {
					reply = std::move(it->second);
					calls_.erase(it);
				}
			}
			if (reply) reply(p["response"]);
		} else if (method == "proc/resize") {
			if (auto s = stream_of(p); s && s->pty) s->pty->resize(std::max(2, p["rows"].as_int(24)), std::max(2, p["cols"].as_int(80)));
		} else if (method == "proc/kill") {
			if (auto s = stream_of(p)) {
				if (s->pty) s->pty->hang_up();
				if (s->process) s->process->terminate();
				if (s->socket != net::invalid_socket()) net::shutdown_both(s->socket);
			}
		}
	}

	WriteFn write_;
	bool bridged_ = false;
	std::string bridge_endpoint_;
	std::atomic<uint64_t> next_call_{ 0 };
	std::map<uint64_t, ipc::Server::Reply> calls_;
	std::mutex write_mutex_;
	bool broken_ = false;
	std::atomic<bool> exit_{ false };
	std::mutex mutex_;
	std::map<double, std::shared_ptr<std::atomic<bool>>> cancels_;
	std::map<uint64_t, std::unique_ptr<TreeWatcher>> watches_;
	std::unordered_map<uint64_t, std::shared_ptr<Stream>> streams_;
	std::unordered_map<uint64_t, std::shared_ptr<PersistentPty>> persistent_; // by this client's stream id
	std::atomic<uint64_t> next_watch_{ 0 }, next_stream_{ 0 };
	// declared last: destroyed (joined) first, while what their tasks use still exists
	WorkPool long_pool_{ 8 };
	WorkPool pool_{ 4 };
};

} // namespace

int serve(const std::function<long(char*, size_t)>& read, const std::function<bool(std::string_view)>& write, bool bridge) {
	// a line the client looks for among whatever the login shell printed first
	if (!write(std::string(kServerMarker) + " " + std::to_string(kProtocolVersion) + "\n")) return 1;
	int code = 0;
	{
		Server server(write);
		if (bridge) server.start_bridge();
		FrameDecoder decoder;
		std::string buffer(256 * 1024, '\0');
		while (!server.exiting()) {
			const long n = read(buffer.data(), buffer.size());
			if (n <= 0) break; // the client went away
			decoder.feed(std::string_view(buffer.data(), static_cast<size_t>(n)));
			while (std::optional<Frame> frame = decoder.next()) {
				server.handle(std::move(*frame));
				if (server.exiting()) break;
			}
			if (decoder.failed()) {
				std::fprintf(stderr, "odin-editor --remote-server: %s\n", decoder.error().c_str());
				log::error("frame decoder: " + decoder.error());
				code = 2;
				break;
			}
		}
		server.stop_all();
	}
	return code;
}

namespace {

// stdin / stdout as the protocol's byte streams (fd 1 becomes stderr: a stray printf never lands
// in a frame); SIGTERM / SIGHUP end the protocol loop, so what was started here is stopped
struct Stdio {
	std::function<long(char*, size_t)> read;
	std::function<bool(std::string_view)> write;
};

#ifndef _WIN32
// SIGTERM / SIGHUP seen (take_stdio): a relay blocked in recv() ends on the EINTR that follows (on
// Linux close(0) does not wake a thread blocked reading it)
volatile std::sig_atomic_t g_transport_ended = 0;
#endif

Stdio take_stdio() {
#ifdef _WIN32
	_setmode(_fileno(stdin), _O_BINARY);
	_setmode(_fileno(stdout), _O_BINARY);
	auto read = [](char* buffer, size_t size) -> long { return _read(0, buffer, static_cast<unsigned>(size)); };
	auto write = [](std::string_view bytes) {
		while (!bytes.empty()) {
			const int n = _write(1, bytes.data(), static_cast<unsigned>(std::min<size_t>(bytes.size(), 1 << 20)));
			if (n <= 0) return false;
			bytes.remove_prefix(static_cast<size_t>(n));
		}
		return true;
	};
#else
	// what the parent blocked or ignored (an editor's threads) is not ours: SIGTERM / SIGHUP end the server
	sigset_t none;
	sigemptyset(&none);
	sigprocmask(SIG_SETMASK, &none, nullptr);
	// SIGTERM / SIGHUP (the transport ended: ssh's session hung up, the editor quit) end the
	// protocol loop instead of the process: stop_all() then ends what was started here (programs,
	// in process groups of their own, would otherwise outlive the server)
	struct sigaction ending {};
	ending.sa_handler = [](int) { // the read loop sees the end (async-signal-safe)
		g_transport_ended = 1;
		::close(0);
	};
	sigemptyset(&ending.sa_mask);
	ending.sa_flags = 0;
	sigaction(SIGTERM, &ending, nullptr);
	sigaction(SIGHUP, &ending, nullptr);
	std::signal(SIGINT, SIG_DFL);
	std::signal(SIGPIPE, SIG_IGN); // a client gone: writes fail instead of killing the server
	// the protocol gets a descriptor of its own; fd 1 becomes stderr, so a stray printf (ours or a
	// library's) never lands in the middle of a frame. Neither goes to the processes started here.
	static int out = ::dup(1);
	if (out < 0) out = 1;
	::fcntl(out, F_SETFD, FD_CLOEXEC);
	::fcntl(0, F_SETFD, FD_CLOEXEC);
	::dup2(2, 1);
	auto read = [](char* buffer, size_t size) -> long {
		for (;;) {
			const ssize_t n = ::read(0, buffer, size);
			if (n < 0 && errno == EINTR) continue;
			return static_cast<long>(n);
		}
	};
	auto write = [](std::string_view bytes) {
		while (!bytes.empty()) {
			const ssize_t n = ::write(out, bytes.data(), bytes.size());
			if (n < 0 && errno == EINTR) continue;
			if (n <= 0) return false;
			bytes.remove_prefix(static_cast<size_t>(n));
		}
		return true;
	};
#endif
	return { read, write };
}

#ifndef _WIN32
// the persistent server's socket: beside the binary (one per binary: a reinstalled server starts a
// new one), in the temporary folder when that path is too long for a socket
std::string mux_socket_path() {
	std::error_code ec;
	const fs::path exe = files::executable_path();
	const auto size = fs::file_size(exe, ec);
	struct stat st {};
	const long long mtime = ::stat(exe.c_str(), &st) == 0 ? static_cast<long long>(st.st_mtime) : 0;
	uint64_t h = 1469598103934665603ull;
	for (char c : files::generic(exe) + std::format(":{}:{}", static_cast<unsigned long long>(ec ? 0 : size), mtime)) {
		h ^= static_cast<unsigned char>(c);
		h *= 1099511628211ull;
	}
	const std::string name = std::format("mux-{:08x}.sock", static_cast<uint32_t>(h ^ (h >> 32)));
	const std::string beside = files::generic(exe.parent_path() / name);
	sockaddr_un probe{};
	if (beside.size() + 1 <= sizeof(probe.sun_path)) return beside;
	const std::string dir = std::format("/tmp/custom-editor-{}", static_cast<long>(::getuid()));
	::mkdir(dir.c_str(), 0700);
	return dir + "/" + name;
}

int connect_unix(const std::string& path) {
	const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0) return -1;
	sockaddr_un addr{};
	addr.sun_family = AF_UNIX;
	std::snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path.c_str());
	if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
		::close(fd);
		return -1;
	}
	::fcntl(fd, F_SETFD, FD_CLOEXEC);
	return fd;
}

bool send_all_fd(int fd, std::string_view bytes) {
	while (!bytes.empty()) {
		const ssize_t n = ::send(fd, bytes.data(), bytes.size(), 0);
		if (n < 0 && errno == EINTR) continue;
		if (n <= 0) return false;
		bytes.remove_prefix(static_cast<size_t>(n));
	}
	return true;
}

// the persistent server, started detached (its own session: the transport's hang-up does not reach it)
bool start_mux(const std::string& socket_path, int keep_minutes) {
	const std::string exe = files::generic(files::executable_path());
	const std::string log = files::generic(files::executable_path().parent_path() / "mux.log");
	const pid_t pid = ::fork();
	if (pid < 0) return false;
	if (pid == 0) {
		::setsid();
		if (::fork() != 0) ::_exit(0);
		const int null = ::open("/dev/null", O_RDWR);
		const int err = ::open(log.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0600);
		::dup2(null, 0);
		::dup2(null, 1);
		::dup2(err >= 0 ? err : null, 2);
		for (int fd = 3; fd < 256; ++fd) ::close(fd);
		const std::string mux_arg = "--mux=" + socket_path, keep_arg = std::format("--persist={}", keep_minutes);
		::execl(exe.c_str(), exe.c_str(), "--remote-server", mux_arg.c_str(), keep_arg.c_str(), static_cast<char*>(nullptr));
		::_exit(127);
	}
	int status = 0;
	::waitpid(pid, &status, 0); // the first child ends at once (the server is its child)
	return true;
}
#endif

} // namespace

int run_server() {
	const Stdio io = take_stdio();
	return serve(io.read, io.write, true);
}

int run_persistent(int keep_minutes) {
#ifdef _WIN32
	(void)keep_minutes;
	return run_server(); // no persistent server on Windows hosts: terminals end with the transport
#else
	const std::string path = mux_socket_path();
	int fd = connect_unix(path);
	if (fd < 0 && start_mux(path, keep_minutes)) {
		for (int i = 0; i < 100 && fd < 0; ++i) {
			::usleep(50 * 1000);
			fd = connect_unix(path);
		}
	}
	if (fd < 0) {
		std::fprintf(stderr, "odin-editor --remote-server: no persistent server (%s): this connection's terminals end with it\n", path.c_str());
		return run_server();
	}
	// a relay: the transport's stdin to the persistent server, its answers to stdout
	signal(SIGPIPE, SIG_IGN);
	const Stdio io = take_stdio();
	std::thread up([fd, read = io.read] {
		std::string buffer(256 * 1024, '\0');
		for (;;) {
			const long n = read(buffer.data(), buffer.size());
			if (n <= 0 || !send_all_fd(fd, std::string_view(buffer.data(), static_cast<size_t>(n)))) break;
		}
		::shutdown(fd, SHUT_RDWR); // the transport ended: the server detaches this client
	});
	std::string buffer(256 * 1024, '\0');
	for (;;) {
		const ssize_t n = ::recv(fd, buffer.data(), buffer.size(), 0);
		if (n < 0 && errno == EINTR && !g_transport_ended) continue;
		if (n <= 0 || !io.write(std::string_view(buffer.data(), static_cast<size_t>(n)))) break;
	}
	::shutdown(fd, SHUT_RDWR);
	::close(fd);
	up.detach();
	::_exit(0); // the stdin reader may still wait in read()
#endif
}

int run_mux(const std::string& socket_path, int keep_minutes) {
#ifdef _WIN32
	(void)socket_path;
	(void)keep_minutes;
	return 2;
#else
	mux().keep_minutes = std::max(1, keep_minutes);
	signal(SIGPIPE, SIG_IGN);
	signal(SIGHUP, SIG_IGN);
	// one per socket: a second one (two transports starting at once) leaves
	const std::string lock_path = socket_path + ".lock";
	const int lock = ::open(lock_path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
	if (lock < 0 || ::flock(lock, LOCK_EX | LOCK_NB) != 0) return 0;
	::unlink(socket_path.c_str());
	const int listener = ::socket(AF_UNIX, SOCK_STREAM, 0);
	sockaddr_un addr{};
	addr.sun_family = AF_UNIX;
	std::snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", socket_path.c_str());
	const mode_t mask = ::umask(0077); // the user's own: nobody else attaches to its shells
	const bool bound = listener >= 0 && ::bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0 && ::listen(listener, 16) == 0;
	::umask(mask);
	if (!bound) {
		std::fprintf(stderr, "odin-editor --mux: cannot listen on %s\n", socket_path.c_str());
		log::error("--mux: cannot listen on " + socket_path);
		return 1;
	}
	::fcntl(listener, F_SETFD, FD_CLOEXEC);
	std::fprintf(stderr, "odin-editor --mux: %s (terminals kept %d min)\n", socket_path.c_str(), mux().keep_minutes);
	// with no client and no terminal for this long, it ends (ODIN_MUX_IDLE_MS for the tests)
	long idle_ms = 60000;
	if (const char* v = brand::env("MUX_IDLE_MS"); v && *v) idle_ms = std::max(100L, std::atol(v));
	auto idle_since = std::chrono::steady_clock::now();
	while (!mux().stop) {
		pollfd pfd{ listener, POLLIN, 0 };
		const int ready = ::poll(&pfd, 1, 500);
		if (ready > 0 && (pfd.revents & POLLIN)) {
			const int fd = ::accept(listener, nullptr, nullptr);
			if (fd >= 0) {
				::fcntl(fd, F_SETFD, FD_CLOEXEC);
				++mux().clients;
				std::thread([fd] {
					auto read = [fd](char* buffer, size_t size) -> long {
						for (;;) {
							const ssize_t n = ::recv(fd, buffer, size, 0);
							if (n < 0 && errno == EINTR) continue;
							return static_cast<long>(n);
						}
					};
					auto write = [fd](std::string_view bytes) { return send_all_fd(fd, bytes); };
					serve(read, write, true);
					::shutdown(fd, SHUT_RDWR);
					::close(fd);
					--mux().clients;
				}).detach();
			}
		}
		mux().expire();
		if (!mux().idle()) idle_since = std::chrono::steady_clock::now();
		else if (std::chrono::steady_clock::now() - idle_since > std::chrono::milliseconds(idle_ms)) break;
	}
	::unlink(socket_path.c_str());
	{
		std::vector<std::shared_ptr<PersistentPty>> all;
		{
			std::lock_guard l(mux().mutex);
			for (auto& [id, pp] : mux().sessions) all.push_back(pp);
			mux().sessions.clear();
		}
		for (auto& pp : all) pp->stop();
	}
	std::fprintf(stderr, "odin-editor --mux: done\n");
	::_exit(0); // client threads may still be in a read
#endif
}

} // namespace ed::remote

namespace ed::remote {

void set_daemon_handler(DaemonHandler handler) { daemon_handler() = handler; }

int run_server_args(int argc, char** argv) {
	int keep = 0;
	std::string socket;
	for (int i = 1; i < argc; ++i) {
		const std::string_view a = argv[i];
		if (a.starts_with("--persist=")) keep = std::atoi(argv[i] + 10);
		else if (a.starts_with("--mux=")) socket = std::string(a.substr(6));
	}
	if (!socket.empty()) return run_mux(socket, keep);
	if (keep > 0) return run_persistent(keep);
	return run_server();
}

} // namespace ed::remote
