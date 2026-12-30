// The Host of a remote target: each call becomes requests on its Connection (docs/remote.md).
#include "remote/connection.hpp"
#include "remote/host.hpp"

#include <atomic>
#include <chrono>
#include <map>
#include <mutex>

namespace ed::remote {

namespace {

std::string new_token() {
	static std::atomic<unsigned> counter{ 0 };
	return std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(++counter);
}

class RemoteOp final : public Op {
public:
	std::weak_ptr<Connection> connection;
	std::atomic<uint64_t> id{ 0 };
	std::atomic<bool> cancelled{ false };
	void cancel() override {
		cancelled = true;
		if (auto c = connection.lock(); c && id) c->cancel(id);
	}
};

class RemoteProcess;

class RemoteHost final : public Host, public std::enable_shared_from_this<RemoteHost> {
public:
	explicit RemoteHost(std::shared_ptr<Connection> connection) : connection_(std::move(connection)) {}
	~RemoteHost() override {
		connection_->remove_listener(listener_);
		connection_->on_notification({});
	}

	void attach() {
		std::weak_ptr<RemoteHost> weak = weak_from_this();
		listener_ = connection_->add_listener([weak](Connection::State state, const std::string&) {
			if (auto self = weak.lock()) self->on_state(state);
		});
		connection_->on_notification([weak](const std::string& method, const Json& params, std::string_view body) {
			if (auto self = weak.lock()) self->on_notification(method, params, body);
		});
		if (connection_->connected()) on_state(Connection::State::Connected);
	}

	bool remote() const override { return true; }
	Target target() const override { return connection_->target(); }
	bool connected() const override { return connection_->connected(); }
	std::string home() const override { return connection_->info().home; }
	std::string server_executable() const override { return connection_->info().exe; }

	void stat(const std::string& path, std::function<void(Result<FileStat>)> done) override {
		connection_->request("fs/stat", Json::object({ { "path", path } }), {}, [done = std::move(done)](Reply r) {
			if (!r.ok()) return done(Result<FileStat>::failure(*r.error));
			done({ stat_from(r.result), std::nullopt });
		});
	}

	void list(const std::string& path, std::function<void(Result<std::vector<DirEntry>>)> done) override {
		connection_->request("fs/list", Json::object({ { "path", path } }), {}, [done = std::move(done)](Reply r) {
			if (!r.ok()) return done(Result<std::vector<DirEntry>>::failure(*r.error));
			std::vector<DirEntry> out;
			for (const Json& e : r.result["entries"].items()) {
				DirEntry d;
				d.name = e[0].as_string();
				d.is_dir = e[1].as_string() == "d";
				d.size = static_cast<uint64_t>(e[2].as_number());
				d.mtime_ns = std::strtoll(e[3].as_string().c_str(), nullptr, 10);
				d.is_link = e[4].as_bool();
				out.push_back(std::move(d));
			}
			done({ std::move(out), std::nullopt });
		});
	}

	void read_range(const std::string& path, uint64_t offset, size_t length, std::function<void(Result<FileData>)> done) override {
		connection_->request("fs/read",
			Json::object({ { "path", path }, { "offset", static_cast<double>(offset) }, { "length", static_cast<double>(std::min(length, kFileChunk)) } }), {},
			[done = std::move(done)](Reply r) {
				if (!r.ok()) return done(Result<FileData>::failure(*r.error));
				done({ FileData{ std::move(r.body), stat_from(r.result) }, std::nullopt });
			});
	}

	// in 1 MiB ranges, one after the other: other requests go between them
	void read(const std::string& path, std::function<void(Result<FileData>)> done) override {
		struct State {
			std::string path;
			FileData data;
			std::function<void(Result<FileData>)> done;
		};
		auto state = std::make_shared<State>(State{ path, {}, std::move(done) });
		auto self = shared_from_this();
		auto next = std::make_shared<std::function<void()>>();
		*next = [self, state, next] {
			const uint64_t offset = state->data.data.size();
			self->connection_->request("fs/read",
				Json::object({ { "path", state->path }, { "offset", static_cast<double>(offset) }, { "length", static_cast<double>(kFileChunk) } }), {},
				[self, state, next, offset](Reply r) {
					if (!r.ok()) {
						auto done = std::move(state->done);
						*next = nullptr; // breaks the cycle
						return done(Result<FileData>::failure(*r.error));
					}
					const FileStat st = stat_from(r.result);
					// the file changed between two ranges: start over (once it settles)
					if (offset > 0 && !st.same_content_stamp(state->data.stat)) state->data.data.clear();
					state->data.stat = st;
					state->data.data += r.body;
					if (r.result["eof"].as_bool() || r.body.empty()) {
						auto done = std::move(state->done);
						Result<FileData> result{ std::move(state->data), std::nullopt };
						*next = nullptr;
						return done(std::move(result));
					}
					(*next)();
				});
		};
		(*next)();
	}

	void write(const std::string& path, std::string data, std::optional<FileStat> expect, std::function<void(Result<FileStat>)> done) override {
		struct State {
			std::string path, token, data;
			std::optional<FileStat> expect;
			uint64_t offset = 0;
			std::function<void(Result<FileStat>)> done;
		};
		auto state = std::make_shared<State>(State{ path, new_token(), std::move(data), expect, 0, std::move(done) });
		auto self = shared_from_this();
		auto next = std::make_shared<std::function<void()>>();
		*next = [self, state, next] {
			const size_t n = std::min(kFileChunk, state->data.size() - static_cast<size_t>(state->offset));
			const bool final = state->offset + n >= state->data.size();
			Json params = Json::object({ { "path", state->path }, { "token", state->token }, { "offset", static_cast<double>(state->offset) }, { "final", final } });
			if (state->offset == 0 && state->expect) params.set("expect", stat_json(*state->expect));
			self->connection_->request("fs/write", std::move(params), state->data.substr(static_cast<size_t>(state->offset), n),
				[state, next, n, final](Reply r) {
					if (!r.ok() || final) {
						auto done = std::move(state->done);
						*next = nullptr;
						if (!r.ok()) return done(Result<FileStat>::failure(*r.error));
						return done({ stat_from(r.result), std::nullopt });
					}
					state->offset += n;
					(*next)();
				});
		};
		(*next)();
	}

	void rename(const std::string& from, const std::string& to, bool overwrite, std::function<void(Result<bool>)> done) override {
		simple("fs/rename", Json::object({ { "from", from }, { "to", to }, { "overwrite", overwrite } }), std::move(done));
	}
	void remove(const std::string& path, bool recursive, std::function<void(Result<bool>)> done) override {
		simple("fs/remove", Json::object({ { "path", path }, { "recursive", recursive } }), std::move(done));
	}
	void mkdir(const std::string& path, bool parents, std::function<void(Result<bool>)> done) override {
		simple("fs/mkdir", Json::object({ { "path", path }, { "parents", parents } }), std::move(done));
	}

	uint64_t watch(const std::string& path, bool recursive, std::function<void(std::vector<Change>&&)> on_changes) override {
		uint64_t id;
		{
			std::lock_guard lock(mutex_);
			id = ++next_watch_;
			watches_[id] = { path, recursive, std::move(on_changes), 0 };
		}
		subscribe(id);
		return id;
	}

	void unwatch(uint64_t id) override {
		uint64_t server = 0;
		{
			std::lock_guard lock(mutex_);
			auto it = watches_.find(id);
			if (it == watches_.end()) return;
			server = it->second.server;
			watches_.erase(it);
		}
		if (server) connection_->request("fs/unwatch", Json::object({ { "watch", static_cast<double>(server) } }), {}, {});
	}

	std::shared_ptr<Op> index(std::vector<IndexRoot> roots, size_t max, std::function<void(std::vector<IndexEntry>&&)> on_batch,
		std::function<void(Result<size_t>)> done) override {
		auto op = std::make_shared<RemoteOp>();
		op->connection = connection_;
		Json list = Json::array();
		for (const IndexRoot& r : roots)
			list.push(Json::object({ { "path", r.path }, { "prefix", r.prefix }, { "root", r.root }, { "root_entry", r.root_entry }, { "base_depth", r.base_depth }, { "no_links", r.no_links } }));
		op->id = connection_->request("fs/index", Json::object({ { "roots", std::move(list) }, { "max", static_cast<double>(max) } }), {},
			[done = std::move(done)](Reply r) {
				if (!r.ok()) return done(Result<size_t>::failure(*r.error));
				done({ static_cast<size_t>(r.result["count"].as_number()), std::nullopt });
			},
			[on_batch = std::move(on_batch), op](const Json& p, std::string_view) {
				if (op->cancelled) return;
				std::vector<IndexEntry> batch;
				batch.reserve(p["entries"].size());
				for (const Json& e : p["entries"].items()) batch.push_back({ e[0].as_string(), e[1].as_int() != 0, e[2].as_int(), e[3].as_int() });
				on_batch(std::move(batch));
			});
		return op;
	}

	std::shared_ptr<Op> search(SearchQuery q, std::function<void(std::vector<text_search::FileHits>&&)> on_batch,
		std::function<void(Result<SearchSummary>)> done) override {
		auto op = std::make_shared<RemoteOp>();
		op->connection = connection_;
		Json overrides = Json::object();
		for (const auto& [rel, text] : q.overrides) overrides.set(rel, Json(text));
		Json params = Json::object({ { "root", q.root }, { "query", q.query }, { "match_case", q.options.match_case }, { "whole_word", q.options.whole_word },
			{ "regex", q.options.regex }, { "include", q.include }, { "exclude", q.exclude }, { "max_hits", static_cast<double>(q.max_hits) },
			{ "max_file_size", static_cast<double>(q.max_file_size) }, { "no_links", q.no_links }, { "overrides", std::move(overrides) } });
		op->id = connection_->request("search/text", std::move(params), {},
			[done = std::move(done)](Reply r) {
				if (!r.ok()) return done(Result<SearchSummary>::failure(*r.error));
				done({ { static_cast<size_t>(r.result["files"].as_number()), static_cast<size_t>(r.result["hits"].as_number()), r.result["limited"].as_bool() },
					std::nullopt });
			},
			[on_batch = std::move(on_batch), op](const Json& p, std::string_view) {
				if (op->cancelled) return;
				std::vector<text_search::FileHits> batch;
				for (const Json& f : p["files"].items()) {
					text_search::FileHits fh;
					fh.path = f["path"].as_string();
					for (const Json& h : f["hits"].items()) fh.hits.push_back({ h[0].as_int(), h[1].as_int(), h[2].as_int(), h[3].as_string() });
					batch.push_back(std::move(fh));
				}
				on_batch(std::move(batch));
			});
		return op;
	}

	void exec(std::vector<std::string> argv, std::string cwd, std::vector<std::string> env, std::string input,
		std::function<void(Result<ExecResult>)> done) override {
		Json a = Json::array(), e = Json::array();
		for (const std::string& s : argv) a.push(Json(s));
		for (const std::string& s : env) e.push(Json(s));
		// the output comes in progress frames (proc/exec.out), the code in the answer
		auto output = std::make_shared<ExecResult>();
		connection_->request("proc/exec", Json::object({ { "argv", std::move(a) }, { "cwd", cwd.empty() ? std::string("~") : cwd }, { "env", std::move(e) } }),
			std::move(input),
			[done = std::move(done), output](Reply r) {
				if (!r.ok()) return done(Result<ExecResult>::failure(*r.error));
				output->code = r.result["code"].as_int(-1);
				done({ std::move(*output), std::nullopt });
			},
			[output](const Json& p, std::string_view body) { (p["fd"].as_int(1) == 2 ? output->err : output->out).append(body); });
	}

	std::shared_ptr<ProcessHandle> spawn(SpawnSpec spec, SpawnCallbacks cb) override;
	std::shared_ptr<ProcessHandle> attach(std::string session, int rows, int cols, SpawnCallbacks cb) override;
	void terminal_sessions(std::function<void(Result<std::vector<TerminalSession>>)> done) override;
	void request(const std::string& method, Json params, std::function<void(Result<Json>)> done) override {
		connection_->request(method, std::move(params), {}, [done = std::move(done)](Reply r) {
			if (!r.ok()) return done(Result<Json>::failure(*r.error));
			done({ std::move(r.result), std::nullopt });
		});
	}
	int latency_ms() override {
		const auto rtt = connection_->ping();
		return rtt ? static_cast<int>(rtt->count()) : -1;
	}
	std::shared_ptr<ProcessHandle> connect_tcp(std::string host, int port, SpawnCallbacks cb) override;
	void ports(std::function<void(Result<std::vector<net::ListeningPort>>)> done) override {
		connection_->request("net/ports", Json::object(), {}, [done = std::move(done)](Reply r) {
			if (!r.ok()) return done(Result<std::vector<net::ListeningPort>>::failure(*r.error));
			std::vector<net::ListeningPort> out;
			for (const Json& p : r.result["ports"].items())
				out.push_back({ p["port"].as_int(), p["address"].as_string(), static_cast<long>(p["pid"].as_number()), p["process"].as_string() });
			done({ std::move(out), std::nullopt });
		});
	}

	// a process's end (proc/exit, or the connection lost)
	void process_exit(uint64_t stream, int code, bool lost = false);
	void process_stderr(uint64_t stream, std::string_view data);
	void ipc_call(uint64_t call, const Json& request);
	void forget_process(uint64_t stream) {
		std::lock_guard lock(mutex_);
		processes_.erase(stream);
	}
	Connection& connection() { return *connection_; }

private:
	struct Watch {
		std::string path;
		bool recursive = true;
		std::function<void(std::vector<Change>&&)> on_changes;
		uint64_t server = 0; // its id on the server (changes with each connection)
	};

	void simple(const char* method, Json params, std::function<void(Result<bool>)> done) {
		connection_->request(method, std::move(params), {}, [done = std::move(done)](Reply r) {
			if (!done) return;
			if (!r.ok()) return done(Result<bool>::failure(*r.error));
			done({ true, std::nullopt });
		});
	}

	void subscribe(uint64_t id) {
		std::string path;
		bool recursive = true;
		{
			std::lock_guard lock(mutex_);
			auto it = watches_.find(id);
			if (it == watches_.end()) return;
			path = it->second.path;
			recursive = it->second.recursive;
		}
		std::weak_ptr<RemoteHost> weak = weak_from_this();
		connection_->request("fs/watch", Json::object({ { "path", path }, { "recursive", recursive } }), {}, [weak, id](Reply r) {
			auto self = weak.lock();
			if (!self || !r.ok()) return; // not connected: subscribed again once it is
			std::lock_guard lock(self->mutex_);
			if (auto it = self->watches_.find(id); it != self->watches_.end()) it->second.server = static_cast<uint64_t>(r.result["watch"].as_number());
		});
	}

	void on_state(Connection::State state) {
		if (state == Connection::State::Connected) {
			const int generation = connection_->generation();
			std::vector<uint64_t> ids;
			{
				std::lock_guard lock(mutex_);
				if (generation == subscribed_generation_) return;
				subscribed_generation_ = generation;
				for (auto& [id, w] : watches_) {
					w.server = 0;
					ids.push_back(id);
				}
			}
			for (uint64_t id : ids) subscribe(id);
			reattach_suspended();
			return;
		}
		// the connection went away: its processes are gone with it, but the terminals a persistent
		// server keeps wait for the reconnect (attached again then)
		const bool coming_back = state == Connection::State::Reconnecting || state == Connection::State::Connecting ||
			state == Connection::State::Installing;
		suspend_or_end(coming_back);
	}

	void suspend_or_end(bool coming_back);
	void reattach_suspended();

	void on_notification(const std::string& method, const Json& params, std::string_view body) {
		if (method == "fs/changed") {
			const uint64_t server = static_cast<uint64_t>(params["watch"].as_number());
			std::function<void(std::vector<Change>&&)> fn;
			{
				std::lock_guard lock(mutex_);
				for (const auto& [id, w] : watches_)
					if (w.server == server) fn = w.on_changes;
			}
			if (!fn) return;
			std::vector<Change> changes;
			for (const Json& c : params["changes"].items()) changes.push_back({ c["path"].as_string(), change_type_from(c["type"].as_string()) });
			fn(std::move(changes));
		} else if (method == "proc/exit") {
			process_exit(static_cast<uint64_t>(params["stream"].as_number()), params["code"].as_int(-1));
		} else if (method == "proc/stderr") {
			process_stderr(static_cast<uint64_t>(params["stream"].as_number()), body);
		} else if (method == "ipc/call") {
			// a helper on the remote (odin-editor --mcp started by Claude there) calls the editor
			ipc_call(static_cast<uint64_t>(params["call"].as_number()), params["message"]);
		}
	}

	std::shared_ptr<Connection> connection_;
	int listener_ = 0;
	std::mutex mutex_;
	std::map<uint64_t, Watch> watches_;
	uint64_t next_watch_ = 0;
	int subscribed_generation_ = 0;
	std::map<uint64_t, std::weak_ptr<RemoteProcess>> processes_;
	std::vector<std::weak_ptr<RemoteProcess>> suspended_; // persistent terminals waiting for the reconnect

	friend class RemoteProcess;
};

class RemoteProcess final : public ProcessHandle, public std::enable_shared_from_this<RemoteProcess> {
public:
	// `socket`: a TCP connection of net/connect (its stream's eof is its end: no proc/exit)
	RemoteProcess(std::shared_ptr<RemoteHost> host, SpawnCallbacks cb, bool socket = false)
		: host_(std::move(host)), cb_(std::move(cb)), socket_(socket) {}
	~RemoteProcess() override {
		kill();
		if (stream_) {
			host_->connection().drop_stream(stream_);
			host_->forget_process(stream_);
		}
	}

	// a persistent terminal of the host (proc/spawn persist, proc/attach)
	void set_session(std::string session) {
		std::lock_guard lock(mutex_);
		session_ = std::move(session);
	}
	bool persistent() {
		std::lock_guard lock(mutex_);
		return !session_.empty() && !killed_ && !exited_;
	}
	// the transport dropped: the terminal waits on the host; what is typed meanwhile is queued
	void suspend() {
		uint64_t old;
		{
			std::lock_guard lock(mutex_);
			old = std::exchange(stream_, 0);
			unacked_ = 0;
		}
		if (old) host_->connection().drop_stream(old);
		if (cb_.on_output) cb_.on_output("\r\n\x1b[2m[connection lost: reconnecting; the shell keeps running on the host]\x1b[0m\r\n");
	}
	// connected again: the host's terminal attached, what it printed since replayed
	void reattach() {
		std::string session;
		uint64_t since;
		int rows, cols;
		{
			std::lock_guard lock(mutex_);
			session = session_;
			since = received_;
			rows = size_ ? size_->first : 0;
			cols = size_ ? size_->second : 0;
		}
		std::weak_ptr<RemoteProcess> weak = weak_from_this();
		Json params = Json::object({ { "session", session }, { "since", static_cast<double>(since) } });
		if (rows > 1) {
			params.set("rows", rows);
			params.set("cols", cols);
		}
		host_->connection().request("proc/attach", std::move(params), {}, [weak](Reply r) {
			auto p = weak.lock();
			if (!p) return;
			if (!r.ok()) {
				if (r.error->code == "ENOENT") return p->failed({ "ENDED", "the terminal ended on the host" });
				return p->failed(*r.error);
			}
			if (p->cb_.on_output) p->cb_.on_output("\x1b[2m[reattached]\x1b[0m\r\n");
			p->started(static_cast<uint64_t>(r.result["stream"].as_number()));
		});
	}

	void started(uint64_t stream) {
		std::vector<std::string> queued;
		std::optional<std::pair<int, int>> size;
		bool killed;
		{
			std::lock_guard lock(mutex_);
			stream_ = stream;
			started_once_ = true;
			queued.swap(queued_);
			size = size_;
			killed = killed_;
		}
		{
			std::lock_guard lock(host_->mutex_);
			host_->processes_[stream] = weak_from_this();
		}
		std::weak_ptr<RemoteProcess> weak = weak_from_this();
		host_->connection().set_stream(stream, [weak](std::string_view data, bool eof) {
			auto self = weak.lock();
			if (!self) return;
			if (!data.empty()) {
				std::lock_guard lock(self->mutex_);
				self->received_ += data.size();
			}
			if (!data.empty() && self->cb_.on_output) self->cb_.on_output(data);
			if (eof && self->socket_) self->host_->process_exit(self->stream_, 0);
		});
		for (const std::string& d : queued) write(d);
		if (size) resize(size->first, size->second);
		if (close_queued_) close_input();
		if (killed) kill();
	}

	void failed(const Error& e) {
		if (cb_.on_error) cb_.on_error(e);
		exit(-1);
	}

	void stderr_data(std::string_view data) {
		if (!data.empty() && cb_.on_stderr) cb_.on_stderr(data);
	}

	void exit(int code) {
		if (exited_.exchange(true)) return;
		if (cb_.on_exit) cb_.on_exit(code);
	}

	bool write(std::string_view data) override {
		uint64_t stream;
		{
			std::lock_guard lock(mutex_);
			if (!stream_) {
				queued_.emplace_back(data);
				return true;
			}
			stream = stream_;
		}
		return host_->connection().notify(socket_ ? "net/write" : "proc/write", Json::object({ { "stream", static_cast<double>(stream) } }), data);
	}
	void close_input() override {
		uint64_t stream;
		{
			std::lock_guard lock(mutex_);
			if (!stream_) {
				close_queued_ = true;
				return;
			}
			stream = stream_;
		}
		if (socket_ && !exited_) host_->connection().notify("net/close", Json::object({ { "stream", static_cast<double>(stream) } }));
	}
	void resize(int rows, int cols) override {
		uint64_t stream;
		{
			std::lock_guard lock(mutex_);
			size_ = std::make_pair(rows, cols); // also what a reattach asks for
			if (!stream_) return;
			stream = stream_;
		}
		host_->connection().notify("proc/resize", Json::object({ { "stream", static_cast<double>(stream) }, { "rows", rows }, { "cols", cols } }));
	}
	void kill() override {
		uint64_t stream;
		bool waiting = false;
		{
			std::lock_guard lock(mutex_);
			killed_ = true;
			waiting = !stream_ && !session_.empty() && started_once_;
			stream = stream_;
		}
		if (waiting) {
			exit(-1); // closed while waiting for a reconnect: it is not attached again
			return;
		}
		if (!stream) return;
		if (!exited_) host_->connection().notify("proc/kill", Json::object({ { "stream", static_cast<double>(stream) } }));
	}
	void consumed(size_t bytes) override {
		uint64_t stream;
		size_t ack = 0;
		{
			std::lock_guard lock(mutex_);
			unacked_ += bytes;
			if (!stream_ || unacked_ < 32 * 1024) return;
			ack = std::exchange(unacked_, 0);
			stream = stream_;
		}
		host_->connection().notify("stream/ack", Json::object({ { "stream", static_cast<double>(stream) }, { "bytes", static_cast<double>(ack) } }));
	}

private:
	std::shared_ptr<RemoteHost> host_;
	SpawnCallbacks cb_;
	std::mutex mutex_;
	uint64_t stream_ = 0;
	std::string session_;   // a persistent terminal's id on the host
	uint64_t received_ = 0; // its output so far (a reattach asks for what came after)
	bool started_once_ = false;
	std::vector<std::string> queued_;
	std::optional<std::pair<int, int>> size_;
	bool killed_ = false;
	bool socket_ = false, close_queued_ = false;
	size_t unacked_ = 0;
	std::atomic<bool> exited_{ false };
};

void RemoteHost::process_stderr(uint64_t stream, std::string_view data) {
	std::shared_ptr<RemoteProcess> p;
	{
		std::lock_guard lock(mutex_);
		auto it = processes_.find(stream);
		if (it == processes_.end()) return;
		p = it->second.lock();
	}
	if (p) p->stderr_data(data);
}

namespace {
std::mutex& ipc_mutex() {
	static auto* m = new std::mutex;
	return *m;
}
IpcHandler& ipc_handler() {
	static auto* h = new IpcHandler;
	return *h;
}
} // namespace

void RemoteHost::ipc_call(uint64_t call, const Json& request) {
	IpcHandler handler;
	{
		std::lock_guard lock(ipc_mutex());
		handler = ipc_handler();
	}
	std::weak_ptr<Connection> weak = connection_;
	auto reply = [weak, call](Json response) {
		if (auto c = weak.lock()) c->notify("ipc/reply", Json::object({ { "call", static_cast<double>(call) }, { "response", std::move(response) } }));
	};
	if (!handler) return reply(Json::object({ { "error", "the editor does not answer remote requests" } }));
	handler(connection_->target(), request, std::move(reply));
}

void RemoteHost::process_exit(uint64_t stream, int code, bool lost) {
	std::shared_ptr<RemoteProcess> p;
	{
		std::lock_guard lock(mutex_);
		auto it = processes_.find(stream);
		if (it == processes_.end()) return;
		p = it->second.lock();
		processes_.erase(it);
	}
	if (!p) return;
	if (lost) p->failed({ "DISCONNECTED", "connection lost" });
	else p->exit(code);
}

std::shared_ptr<ProcessHandle> RemoteHost::spawn(SpawnSpec spec, SpawnCallbacks cb) {
	auto process = std::make_shared<RemoteProcess>(shared_from_this(), std::move(cb));
	Json argv = Json::array(), env = Json::array();
	for (const std::string& a : spec.argv) argv.push(Json(a));
	for (const std::string& e : spec.env) env.push(Json(e));
	Json params = Json::object({ { "argv", std::move(argv) }, { "cwd", spec.cwd.empty() ? std::string("~") : spec.cwd }, { "env", std::move(env) } });
	if (spec.pty) params.set("pty", Json::object({ { "rows", spec.rows }, { "cols", spec.cols } }));
	else if (spec.stderr_apart) params.set("stderr", true);
	if (spec.pty && spec.persist) params.set("persist", true);
	std::weak_ptr<RemoteProcess> weak = process;
	connection_->request("proc/spawn", std::move(params), {}, [weak](Reply r) {
		auto p = weak.lock();
		if (!p) return;
		if (!r.ok()) return p->failed(*r.error);
		if (const std::string& session = r.result["session"].as_string(); !session.empty()) p->set_session(session);
		p->started(static_cast<uint64_t>(r.result["stream"].as_number()));
	});
	return process;
}

std::shared_ptr<ProcessHandle> RemoteHost::attach(std::string session, int rows, int cols, SpawnCallbacks cb) {
	auto process = std::make_shared<RemoteProcess>(shared_from_this(), std::move(cb));
	process->set_session(std::move(session));
	if (rows > 1) process->resize(rows, cols);
	process->reattach();
	return process;
}

void RemoteHost::terminal_sessions(std::function<void(Result<std::vector<TerminalSession>>)> done) {
	connection_->request("proc/sessions", Json::object(), {}, [done = std::move(done)](Reply r) {
		if (!r.ok()) return done(Result<std::vector<TerminalSession>>::failure(*r.error));
		std::vector<TerminalSession> out;
		for (const Json& t : r.result["sessions"].items())
			out.push_back({ t["session"].as_string(), t["command"].as_string(), t["cwd"].as_string(), t["attached"].as_bool(), t["exited"].as_bool(),
				static_cast<int64_t>(t["started"].as_number()), t["idle"].as_number() });
		done({ std::move(out), std::nullopt });
	});
}

void RemoteHost::suspend_or_end(bool coming_back) {
	std::vector<std::pair<uint64_t, std::shared_ptr<RemoteProcess>>> all;
	std::vector<std::shared_ptr<RemoteProcess>> waiting;
	{
		std::lock_guard lock(mutex_);
		for (const auto& [sid, w] : processes_) all.emplace_back(sid, w.lock());
		for (const auto& w : suspended_)
			if (auto p = w.lock()) waiting.push_back(p);
		if (!coming_back) suspended_.clear();
	}
	for (auto& [sid, p] : all) {
		if (coming_back && p && p->persistent()) {
			{
				std::lock_guard lock(mutex_);
				processes_.erase(sid);
				suspended_.push_back(p);
			}
			p->suspend();
		} else {
			process_exit(sid, -1, true);
		}
	}
	// the connection is over for good: the terminals that waited end now
	if (!coming_back)
		for (auto& p : waiting) p->failed({ "DISCONNECTED", "connection lost" });
}

void RemoteHost::reattach_suspended() {
	std::vector<std::shared_ptr<RemoteProcess>> waiting;
	{
		std::lock_guard lock(mutex_);
		for (const auto& w : suspended_)
			if (auto p = w.lock()) waiting.push_back(p);
		suspended_.clear();
	}
	for (auto& p : waiting) p->reattach();
}

std::shared_ptr<ProcessHandle> RemoteHost::connect_tcp(std::string host, int port, SpawnCallbacks cb) {
	auto connection = std::make_shared<RemoteProcess>(shared_from_this(), std::move(cb), true);
	std::weak_ptr<RemoteProcess> weak = connection;
	connection_->request("net/connect", Json::object({ { "host", host.empty() ? std::string("127.0.0.1") : host }, { "port", port } }), {}, [weak](Reply r) {
		auto p = weak.lock();
		if (!p) return;
		if (!r.ok()) return p->failed(*r.error);
		p->started(static_cast<uint64_t>(r.result["stream"].as_number()));
	});
	return connection;
}

} // namespace

std::shared_ptr<Host> make_remote_host(std::shared_ptr<Connection> connection) {
	auto host = std::make_shared<RemoteHost>(std::move(connection));
	host->attach();
	return host;
}

void set_ipc_handler(IpcHandler handler) {
	std::lock_guard lock(ipc_mutex());
	ipc_handler() = std::move(handler);
}

// ---- the registry ----

namespace {
// never destroyed: hosts may still be in use by threads when the program exits
std::mutex& registry_mutex_ref() {
	static auto* m = new std::mutex;
	return *m;
}
std::unordered_map<std::string, std::shared_ptr<Host>>& registry() {
	static auto* hosts = new std::unordered_map<std::string, std::shared_ptr<Host>>;
	return *hosts;
}
#define registry_mutex registry_mutex_ref()
} // namespace

void register_host(const std::shared_ptr<Host>& host) {
	if (!host || !host->remote()) return;
	std::lock_guard lock(registry_mutex);
	registry()[host->target().key()] = host;
}

void unregister_host(const std::string& key) {
	std::shared_ptr<Host> gone;
	std::lock_guard lock(registry_mutex);
	if (auto it = registry().find(key); it != registry().end()) {
		gone = std::move(it->second);
		registry().erase(it);
	}
}

std::shared_ptr<Host> host_by_key(const std::string& key) {
	if (key.empty()) return local_host();
	std::lock_guard lock(registry_mutex);
	auto it = registry().find(key);
	return it == registry().end() ? nullptr : it->second;
}

Located host_for(const fs::path& editor_path) {
	if (std::optional<Split> s = split_path(editor_path)) return { host_by_key(s->target.key()), s->path };
	return { local_host(), editor_path.generic_string() };
}

} // namespace ed::remote
