#include "remote/routing.hpp"

#include "core/files.hpp"
#include "core/process.hpp"
#include "remote/host.hpp"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <future>
#include <mutex>
#include <thread>

namespace ed::remote {

namespace {

std::atomic<bool> g_installed{ false };
std::thread::id g_ui_thread;

constexpr auto kWait = std::chrono::seconds(60);

bool refuse_here(const char* what, const fs::path& path) {
	if (!blocking_forbidden()) return false;
	static std::atomic<int> said{ 0 };
	if (std::getenv("CUSTOM_EDITOR_REMOTE_TRACE") && said++ < 50) std::fprintf(stderr, "custom_editor: %s of %s refused on the UI thread (remote: worker threads only)\n", what, path.generic_string().c_str());
	return true;
}

// the target's Host and the host path of an editor path (null host: not a URI or not connected)
struct Where {
	std::shared_ptr<Host> host;
	std::string path;
	Target target;
};
Where where(const fs::path& path) {
	Where w;
	const std::optional<Split> s = split_path(path);
	if (!s) return w;
	w.target = s->target;
	w.path = s->path;
	w.host = host_by_key(s->target.key());
	if (w.host && !w.host->connected()) w.host.reset();
	return w;
}

template <class T, class Start>
std::optional<Result<T>> wait_for(Start start) {
	auto promise = std::make_shared<std::promise<Result<T>>>();
	std::future<Result<T>> future = promise->get_future();
	auto once = std::make_shared<std::atomic<bool>>(false);
	start([promise, once](Result<T> r) {
		if (!once->exchange(true)) promise->set_value(std::move(r));
	});
	if (future.wait_for(kWait) != std::future_status::ready) return std::nullopt;
	return future.get();
}

bool is_git(const std::vector<std::string>& argv) {
	if (argv.empty()) return false;
	const std::string& p = argv.front();
	return p == "git" || p.ends_with("/git");
}

ProcessResult routed_run(const std::vector<std::string>& argv, const fs::path& cwd, std::string_view input) {
	if (refuse_here("running a program", cwd)) return {};
	const Where w = where(cwd);
	if (!w.host) return {};
	const std::vector<std::string> a = remote_argv(argv, w.target.key());
	const bool wrapped = a.size() > argv.size();
	std::string in(input);
	// no wait limit: a push or a long `glab` call takes the time it takes; a lost connection fails it
	auto promise = std::make_shared<std::promise<Result<ExecResult>>>();
	std::future<Result<ExecResult>> future = promise->get_future();
	auto once = std::make_shared<std::atomic<bool>>(false);
	w.host->exec(a, w.path, {}, std::move(in), [promise, once](Result<ExecResult> r) {
		if (!once->exchange(true)) promise->set_value(std::move(r));
	});
	Result<ExecResult> r = future.get();
	ProcessResult out;
	if (!r.ok()) {
		// ENOENT: the program is not there (like a local "not started"); else the connection's word
		out.started = r.error->code != "ENOENT";
		out.exit_code = -1;
		out.err = r.error->message;
		return out;
	}
	// `sh -lc 'exec prog'` with no prog: the shell's 127, which a local run reports as "not started"
	if (wrapped && r.value.code == 127 && r.value.out.empty()) return {};
	out.started = true;
	out.exit_code = r.value.code;
	out.out = editor_paths_in_output(argv, std::move(r.value.out), w.target);
	out.err = std::move(r.value.err);
	return out;
}

// Process on a Host's spawned process
class RoutedProcess final : public Process {
public:
	struct State {
		std::mutex mutex;
		std::weak_ptr<ProcessHandle> handle;
		size_t unacked = 0;
		std::atomic<bool> running{ true };
		std::atomic<bool> dead{ false }; // the Process is gone: its callbacks are not called
	};

	RoutedProcess(std::shared_ptr<State> state, std::shared_ptr<ProcessHandle> handle) : state_(std::move(state)), handle_(std::move(handle)) {
		size_t ack = 0;
		{
			std::lock_guard lock(state_->mutex);
			state_->handle = handle_;
			ack = std::exchange(state_->unacked, 0);
		}
		if (ack) handle_->consumed(ack);
	}
	~RoutedProcess() override {
		state_->dead = true;
		if (state_->running) handle_->kill();
	}
	bool write(std::string_view data) override { return state_->running && handle_->write(data); }
	void terminate() override { handle_->kill(); }
	bool running() const override { return state_->running; }

private:
	std::shared_ptr<State> state_;
	std::shared_ptr<ProcessHandle> handle_;
};

std::unique_ptr<Process> routed_spawn(const std::vector<std::string>& argv, const fs::path& cwd, std::function<void(std::string_view)> on_output,
	std::function<void(int)> on_exit, const std::vector<std::string>& extra_env, std::function<void(std::string_view)> on_stderr) {
	const Where w = where(cwd);
	if (!w.host) return nullptr;
	SpawnSpec spec;
	spec.argv = remote_argv(argv, w.target.key());
	spec.cwd = w.path;
	// the editor's own endpoint and event log are this computer's: the server gives its bridge instead
	for (const std::string& e : extra_env) {
		if (e.starts_with("CUSTOM_EDITOR_IPC=") || e.starts_with("CUSTOM_EDITOR_EVENTS=")) continue;
		spec.env.push_back(e);
	}
	spec.stderr_apart = static_cast<bool>(on_stderr);
	auto state = std::make_shared<RoutedProcess::State>();
	SpawnCallbacks cb;
	cb.on_output = [state, on_output = std::move(on_output)](std::string_view data) {
		if (!state->dead && on_output) on_output(data);
		// read: the server may send more (its window)
		std::shared_ptr<ProcessHandle> h;
		{
			std::lock_guard lock(state->mutex);
			h = state->handle.lock();
			if (!h) state->unacked += data.size();
		}
		if (h) h->consumed(data.size());
	};
	if (on_stderr) {
		cb.on_stderr = [state, on_stderr = std::move(on_stderr)](std::string_view data) {
			if (!state->dead) on_stderr(data);
		};
	}
	cb.on_exit = [state, on_exit = std::move(on_exit)](int code) {
		if (!state->running.exchange(false)) return;
		if (!state->dead && on_exit) on_exit(code);
	};
	std::shared_ptr<ProcessHandle> handle = w.host->spawn(std::move(spec), std::move(cb));
	if (!handle) return nullptr;
	return std::make_unique<RoutedProcess>(state, std::move(handle));
}

bool routed_read(const fs::path& path, std::string& out) {
	if (refuse_here("reading", path)) return false;
	const Where w = where(path);
	if (!w.host) return false;
	auto r = wait_for<FileData>([&](auto done) { w.host->read(w.path, done); });
	if (!r || !r->ok()) return false;
	out = std::move(r->value.data);
	return true;
}

bool routed_write(const fs::path& path, std::string_view data) {
	if (refuse_here("writing", path)) return false;
	const Where w = where(path);
	if (!w.host) return false;
	auto r = wait_for<FileStat>([&](auto done) { w.host->write(w.path, std::string(data), std::nullopt, done); });
	return r && r->ok();
}

} // namespace

void install_routing() {
	if (g_installed.exchange(true)) return;
	g_ui_thread = std::this_thread::get_id();
	Process::set_remote_routing({ &routed_run, &routed_spawn });
	files::set_remote_routing({ &routed_read, &routed_write, [](const fs::path& folder) {
		std::vector<std::string> out;
		if (const auto entries = list_blocking(folder)) {
			for (const DirEntry& e : *entries) out.push_back(e.is_dir ? e.name + "/" : e.name);
		}
		return out;
	},
		[](const fs::path& folder, std::vector<files::RemoteEntry>& out) {
			const auto entries = list_blocking(folder);
			if (!entries) return false;
			for (const DirEntry& e : *entries) out.push_back({ e.name, e.is_dir, e.size, e.mtime_ns });
			return true;
		},
		[](const fs::path& path, uint64_t offset, size_t length, std::string& out) {
			if (refuse_here("reading", path)) return false;
			const Where w = where(path);
			if (!w.host) return false;
			auto r = wait_for<FileData>([&](auto done) { w.host->read_range(w.path, offset, length, done); });
			if (!r || !r->ok()) return false;
			out = std::move(r->value.data);
			return true;
		} });
}

bool blocking_forbidden() { return g_installed && std::this_thread::get_id() == g_ui_thread; }

std::vector<std::string> remote_argv(const std::vector<std::string>& argv, const std::string& key) {
	std::vector<std::string> out;
	if (argv.empty()) return out;
	const std::string& program = argv.front();
	// a program by name: the remote login shell's PATH (claude in ~/.local/bin, glab from brew...)
	const bool by_name = program.find('/') == std::string::npos && !is_git(argv);
	if (by_name) out = { "sh", "-lc", "exec \"$0\" \"$@\"" };
	for (const std::string& a : argv) {
		if (is_uri(a)) {
			if (std::optional<Split> s = split(a); s && s->target.key() == key) {
				out.push_back(s->path);
				continue;
			}
		}
		out.push_back(a);
	}
	return out;
}

std::string editor_paths_in_output(const std::vector<std::string>& argv, std::string out, const Target& target) {
	if (!is_git(argv)) return out;
	bool rev_parse = false, worktree_list = false;
	for (size_t i = 1; i < argv.size(); ++i) {
		if (argv[i] == "rev-parse") rev_parse = true;
		if (argv[i] == "worktree" && i + 1 < argv.size() && argv[i + 1] == "list") worktree_list = true;
	}
	if (!rev_parse && !worktree_list) return out;
	std::string mapped;
	size_t start = 0;
	while (start < out.size()) {
		size_t end = out.find('\n', start);
		const bool last = end == std::string::npos;
		if (last) end = out.size();
		std::string_view line(out.data() + start, end - start);
		if (rev_parse && line.starts_with("/")) mapped += join(target, line);
		else if (worktree_list && line.starts_with("worktree /")) mapped += "worktree " + join(target, line.substr(9));
		else mapped += line;
		if (!last) mapped += '\n';
		start = end + 1;
	}
	return mapped;
}

std::optional<FileStat> stat_blocking(const fs::path& path) {
	if (!is_remote_path(path)) return fsops::stat(path.generic_string());
	if (refuse_here("stat", path)) return std::nullopt;
	const Where w = where(path);
	if (!w.host) return std::nullopt;
	auto r = wait_for<FileStat>([&](auto done) { w.host->stat(w.path, done); });
	if (!r || !r->ok()) return std::nullopt;
	return r->value;
}

std::optional<std::vector<DirEntry>> list_blocking(const fs::path& path) {
	if (refuse_here("listing", path)) return std::nullopt;
	std::shared_ptr<Host> host;
	std::string p;
	if (is_remote_path(path)) {
		const Where w = where(path);
		host = w.host;
		p = w.path;
	} else {
		host = local_host();
		p = path.generic_string();
	}
	if (!host) return std::nullopt;
	auto r = wait_for<std::vector<DirEntry>>([&](auto done) { host->list(p, done); });
	if (!r || !r->ok()) return std::nullopt;
	return std::move(r->value);
}

fs::path editor_path(const fs::path& cwd, const std::string& host_path_text) {
	if (const std::optional<Split> s = split_path(cwd); s && host_path_text.starts_with("/")) return fs::path(join(s->target, host_path_text));
	return fs::path(host_path_text);
}

std::string host_path(const fs::path& path) {
	if (const std::optional<Split> s = split_path(path)) return s->path;
	return path.generic_string();
}

} // namespace ed::remote
