// The Host of this machine: the same operations the remote server runs (fs_ops, the tree
// watcher, the index scan, text search, Process, Pty), on worker threads of this process.
#include "remote/host.hpp"

#include "core/files.hpp"
#include "core/process.hpp"
#include "remote/tree_watcher.hpp"
#include "remote/work_pool.hpp"
#include "terminal/pty.hpp"

#include <atomic>
#include <map>
#include <mutex>
#include <thread>

namespace ed::remote {

namespace {

class LocalOp final : public Op {
public:
	std::atomic<bool> cancelled{ false };
	void cancel() override { cancelled = true; }
};

class LocalProcess final : public ProcessHandle {
public:
	std::unique_ptr<Pty> pty;
	std::unique_ptr<Process> process;
	std::thread reader;
	std::atomic<bool> quit{ false };

	~LocalProcess() override {
		quit = true;
		if (pty) pty->hang_up();
		if (process) process->terminate();
		if (reader.joinable()) {
			if (reader.get_id() == std::this_thread::get_id()) reader.detach();
			else reader.join();
		}
		process.reset();
	}
	bool write(std::string_view data) override { return pty ? pty->write(data) : process && process->write(data); }
	void resize(int rows, int cols) override {
		if (pty) pty->resize(rows, cols);
	}
	void kill() override {
		if (pty) pty->hang_up();
		if (process) process->terminate();
	}
};

// a TCP connection of this machine (LocalHost::connect_tcp): a reader thread
class LocalSocket final : public ProcessHandle {
public:
	net::socket_t socket = net::invalid_socket();
	std::thread reader;
	~LocalSocket() override {
		kill();
		if (reader.joinable()) {
			if (reader.get_id() == std::this_thread::get_id()) reader.detach();
			else reader.join();
		}
		net::close_socket(socket);
	}
	bool write(std::string_view data) override { return net::send_all(socket, data); }
	void resize(int, int) override {}
	void kill() override { net::shutdown_both(socket); }
	void close_input() override { net::shutdown_write(socket); }
};

class LocalHost final : public Host {
public:
	bool remote() const override { return false; }
	Target target() const override { return {}; }
	bool connected() const override { return true; }
	std::string home() const override { return files::generic(files::home()); }

	void stat(const std::string& path, std::function<void(Result<FileStat>)> done) override {
		pool_.post([path, done = std::move(done)] { done({ fsops::stat(fsops::expand(path)), std::nullopt }); });
	}
	void list(const std::string& path, std::function<void(Result<std::vector<DirEntry>>)> done) override {
		pool_.post([path, done = std::move(done)] {
			Result<std::vector<DirEntry>> r;
			Error e;
			if (!fsops::list(fsops::expand(path), r.value, e)) r.error = e;
			done(std::move(r));
		});
	}
	void read(const std::string& path, std::function<void(Result<FileData>)> done) override {
		pool_.post([path, done = std::move(done)] {
			Result<FileData> r;
			const std::string p = fsops::expand(path);
			r.value.stat = fsops::stat(p);
			if (!r.value.stat.exists) r.error = Error{ "ENOENT", path + ": no such file" };
			else if (r.value.stat.is_dir()) r.error = Error{ "EISDIR", path + ": is a folder" };
			else if (!files::read(fs::path(p), r.value.data)) r.error = Error{ "EACCES", path + ": cannot be read" };
			done(std::move(r));
		});
	}
	void write(const std::string& path, std::string data, std::optional<FileStat> expect, std::function<void(Result<FileStat>)> done) override {
		pool_.post([path, data = std::move(data), expect, done = std::move(done)] {
			Result<FileStat> r;
			Error e;
			if (!fsops::write_all(fsops::expand(path), data, expect, r.value, e)) r.error = e;
			done(std::move(r));
		});
	}
	void rename(const std::string& from, const std::string& to, bool overwrite, std::function<void(Result<bool>)> done) override {
		pool_.post([from, to, overwrite, done = std::move(done)] {
			Error e;
			const bool ok = fsops::rename(fsops::expand(from), fsops::expand(to), overwrite, e);
			done({ ok, ok ? std::nullopt : std::optional<Error>(e) });
		});
	}
	void remove(const std::string& path, bool recursive, std::function<void(Result<bool>)> done) override {
		pool_.post([path, recursive, done = std::move(done)] {
			Error e;
			const bool ok = fsops::remove(fsops::expand(path), recursive, e);
			done({ ok, ok ? std::nullopt : std::optional<Error>(e) });
		});
	}
	void mkdir(const std::string& path, bool parents, std::function<void(Result<bool>)> done) override {
		pool_.post([path, parents, done = std::move(done)] {
			Error e;
			const bool ok = fsops::mkdir(fsops::expand(path), parents, e);
			done({ ok, ok ? std::nullopt : std::optional<Error>(e) });
		});
	}

	uint64_t watch(const std::string& path, bool recursive, std::function<void(std::vector<Change>&&)> on_changes) override {
		auto watcher = std::make_unique<TreeWatcher>();
		if (!watcher->start(fsops::expand(path), recursive, &file_index::skipped_dir, std::move(on_changes))) return 0;
		std::lock_guard lock(mutex_);
		const uint64_t id = ++next_watch_;
		watches_[id] = std::move(watcher);
		return id;
	}
	void unwatch(uint64_t id) override {
		std::unique_ptr<TreeWatcher> gone;
		std::lock_guard lock(mutex_);
		if (auto it = watches_.find(id); it != watches_.end()) {
			gone = std::move(it->second);
			watches_.erase(it);
		}
	}

	std::shared_ptr<Op> index(std::vector<IndexRoot> roots, size_t max, std::function<void(std::vector<IndexEntry>&&)> on_batch,
		std::function<void(Result<size_t>)> done) override {
		auto op = std::make_shared<LocalOp>();
		long_pool_.post([op, roots = std::move(roots), max, on_batch = std::move(on_batch), done = std::move(done)] {
			std::vector<file_index::ScanRoot> scan;
			for (const IndexRoot& r : roots) scan.push_back({ fs::path(fsops::expand(r.path)), r.prefix, r.root, r.root_entry, r.base_depth, r.no_links });
			const size_t n = file_index::scan(scan, max, &file_index::skipped_dir, [&](std::vector<IndexEntry>&& batch) {
				if (op->cancelled) return false;
				if (!batch.empty()) on_batch(std::move(batch));
				return true;
			});
			if (op->cancelled) done(Result<size_t>::failure({ "CANCELLED", "cancelled" }));
			else done({ n, std::nullopt });
		});
		return op;
	}

	std::shared_ptr<Op> search(SearchQuery query, std::function<void(std::vector<text_search::FileHits>&&)> on_batch,
		std::function<void(Result<SearchSummary>)> done) override {
		auto op = std::make_shared<LocalOp>();
		long_pool_.post([op, query = std::move(query), on_batch = std::move(on_batch), done = std::move(done)] {
			text_search::TreeQuery q;
			q.root = fs::path(fsops::expand(query.root));
			q.matcher = Matcher(query.query, query.options);
			if (!q.matcher.valid()) {
				done(Result<SearchSummary>::failure({ "BADREQ", q.matcher.bad_regex() ? "bad regular expression" : "empty query" }));
				return;
			}
			q.include = GlobList(query.include);
			q.exclude = GlobList(query.exclude);
			q.max_hits = query.max_hits;
			q.max_file_size = query.max_file_size;
			q.no_links = query.no_links;
			q.overrides = query.overrides;
			q.skip_dir = &file_index::skipped_dir;
			const text_search::TreeSummary s = text_search::search_tree(q, op->cancelled, on_batch);
			if (s.cancelled) done(Result<SearchSummary>::failure({ "CANCELLED", "cancelled" }));
			else done({ { s.files, s.hits, s.limited }, std::nullopt });
		});
		return op;
	}

	void exec(std::vector<std::string> argv, std::string cwd, std::vector<std::string> env, std::string input,
		std::function<void(Result<ExecResult>)> done) override {
		long_pool_.post([argv = std::move(argv), cwd = std::move(cwd), env = std::move(env), input = std::move(input), done = std::move(done)] {
			std::vector<std::string> full = argv;
#ifndef _WIN32
			if (!env.empty()) {
				full = { "env" };
				full.insert(full.end(), env.begin(), env.end());
				full.insert(full.end(), argv.begin(), argv.end());
			}
#endif
			const ProcessResult r = Process::run(full, fs::path(fsops::expand(cwd.empty() ? "~" : cwd)), input);
			if (!r.started) done(Result<ExecResult>::failure({ "ENOENT", "cannot run " + (argv.empty() ? std::string("nothing") : argv.front()) }));
			else done({ { r.exit_code, r.out, r.err }, std::nullopt });
		});
	}

	std::shared_ptr<ProcessHandle> spawn(SpawnSpec spec, SpawnCallbacks cb) override {
		auto handle = std::make_shared<LocalProcess>();
		const fs::path cwd(fsops::expand(spec.cwd.empty() ? "~" : spec.cwd));
		if (spec.pty) {
			std::vector<std::string> argv = spec.argv.empty() ? Pty::default_shell() : spec.argv;
			std::vector<std::string> env = { "TERM=xterm-256color", "COLORTERM=truecolor" };
			env.insert(env.end(), spec.env.begin(), spec.env.end());
			handle->pty = Pty::spawn(argv, cwd, env, spec.rows, spec.cols);
			if (!handle->pty) {
				if (cb.on_error) cb.on_error({ "ENOENT", "cannot start " + argv.front() });
				return nullptr;
			}
			LocalProcess* raw = handle.get();
			handle->reader = std::thread([raw, cb] {
				std::string buffer(64 * 1024, '\0');
				while (!raw->quit) {
					const Pty::ReadResult r = raw->pty->read(buffer.data(), buffer.size(), 1000);
					if (r.bytes && cb.on_output) cb.on_output(std::string_view(buffer.data(), r.bytes));
					if (r.eof) break;
				}
				if (cb.on_exit) cb.on_exit(-1);
			});
			return handle;
		}
		if (spec.argv.empty()) {
			if (cb.on_error) cb.on_error({ "BADREQ", "nothing to run" });
			return nullptr;
		}
		handle->process = spec.stderr_apart ? Process::spawn(spec.argv, cwd, cb.on_output, cb.on_exit, spec.env, cb.on_stderr ? cb.on_stderr : [](std::string_view) {})
										   : Process::spawn_tree(spec.argv, cwd, cb.on_output, cb.on_exit, spec.env);
		if (!handle->process) {
			if (cb.on_error) cb.on_error({ "ENOENT", "cannot start " + spec.argv.front() });
			return nullptr;
		}
		return handle;
	}

	std::shared_ptr<ProcessHandle> connect_tcp(std::string host, int port, SpawnCallbacks cb) override {
		std::string error;
		const net::socket_t s = net::connect_tcp(host.empty() ? std::string("127.0.0.1") : host, port, error);
		if (s == net::invalid_socket()) {
			if (cb.on_error) cb.on_error({ "ECONNREFUSED", error });
			return nullptr;
		}
		auto handle = std::make_shared<LocalSocket>();
		handle->socket = s;
		handle->reader = std::thread([s, cb] {
			std::string buffer(64 * 1024, '\0');
			for (;;) {
				const long n = net::recv_some(s, buffer.data(), buffer.size());
				if (n <= 0) break;
				if (cb.on_output) cb.on_output(std::string_view(buffer.data(), static_cast<size_t>(n)));
			}
			if (cb.on_exit) cb.on_exit(0);
		});
		return handle;
	}

	void ports(std::function<void(Result<std::vector<net::ListeningPort>>)> done) override {
		long_pool_.post([done = std::move(done)] { done({ net::listening_ports(), std::nullopt }); });
	}

private:
	WorkPool pool_{ 4 }, long_pool_{ 4 };
	std::mutex mutex_;
	std::map<uint64_t, std::unique_ptr<TreeWatcher>> watches_;
	uint64_t next_watch_ = 0;
};

} // namespace

std::shared_ptr<Host> local_host() {
	// never destroyed: its workers may outlive main()
	static auto* host = new std::shared_ptr<Host>(std::make_shared<LocalHost>());
	return *host;
}

} // namespace ed::remote
