#include "remote/server.hpp"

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

#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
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

	// waits for room in the window; false when the stream is being closed
	bool wait_credit() {
		std::unique_lock lock(mutex);
		cv.wait(lock, [this] { return quit || credit > 0; });
		return !quit;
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

class Server {
public:
	explicit Server(WriteFn write) : write_(std::move(write)) {}
	~Server() {
		bridge_.stop();
		stop_all();
	}

	// The editor bridge (docs/remote.md, "Editor bridge"): an IPC endpoint on this machine whose
	// requests go to the editor over the connection (ipc/call) and whose answers come back
	// (ipc/reply). Its endpoint is CUSTOM_EDITOR_IPC of every process started here, so the MCP
	// server a Claude on this machine starts reaches the editor the user looks at.
	void start_bridge() {
		std::string error;
		const std::string endpoint = ipc::endpoint_for_this_process();
		std::error_code ec;
		fs::create_directories(fs::path(endpoint).parent_path(), ec);
		if (!bridge_.start(endpoint, [this](const Json& request, ipc::Server::Reply reply) {
				const uint64_t call = ++next_call_;
				{
					std::lock_guard lock(mutex_);
					calls_[call] = std::move(reply);
				}
				notify("ipc/call", Json::object({ { "call", static_cast<double>(call) }, { "message", request } })); // not "request": that names a progress
			}, error)) {
			std::fprintf(stderr, "custom_editor --remote-server: no editor bridge (%s)\n", error.c_str());
			return;
		}
		bridge_endpoint_ = endpoint;
#ifdef _WIN32
		_putenv_s(ipc::kEndpointEnv, endpoint.c_str());
#else
		::setenv(ipc::kEndpointEnv, endpoint.c_str(), 1);
#endif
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
		if (method == "shutdown") {
			reply(id, Json::object());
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
		if (method == "search/text" || method == "fs/index" || method == "proc/exec") long_pool_.post(std::move(task));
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
					  { "ipc", bridge_endpoint_ } }));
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
		if (method == "proc/spawn") return spawn(id, p);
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
				if (!raw->wait_credit()) break;
				const long n = net::recv_some(raw->socket, buffer.data(), buffer.size());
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
					if (!raw->wait_credit()) break;
					const Pty::ReadResult r = raw->pty->read(buffer.data(), buffer.size(), 1000);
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
					if (!raw->wait_credit()) return;
					const size_t n = std::min(chunk.size(), kStreamChunk);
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
	ipc::Server bridge_;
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
				std::fprintf(stderr, "custom_editor --remote-server: %s\n", decoder.error().c_str());
				code = 2;
				break;
			}
		}
		server.stop_all();
	}
	return code;
}

int run_server() {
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
	ending.sa_handler = [](int) { ::close(0); }; // the read loop sees the end (async-signal-safe)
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
	return serve(read, write, true);
}

} // namespace ed::remote
