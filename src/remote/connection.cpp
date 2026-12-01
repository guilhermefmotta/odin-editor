#include "remote/connection.hpp"

#include "core/files.hpp"
#include "core/process.hpp"
#include "remote/devcontainer.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <format>

namespace ed::remote {

// ---------------------------------------------------------------------------
//  Options, binaries
// ---------------------------------------------------------------------------

std::vector<std::string> split_command(std::string_view text) {
	std::vector<std::string> out;
	std::string word;
	bool in_word = false;
	char quote = 0;
	for (char c : text) {
		if (quote) {
			if (c == quote) quote = 0;
			else word += c;
			continue;
		}
		if (c == '"' || c == '\'') {
			quote = c;
			in_word = true;
		} else if (std::isspace(static_cast<unsigned char>(c))) {
			if (in_word) out.push_back(std::exchange(word, {}));
			in_word = false;
		} else {
			word += c;
			in_word = true;
		}
	}
	if (in_word) out.push_back(word);
	return out;
}

fs::path locate_server_binary(const std::string& platform, std::vector<std::string>& looked) {
	std::vector<fs::path> candidates;
	const std::string name = "custom_editor";
	if (const char* dir = std::getenv("CUSTOM_EDITOR_REMOTE_BINARIES"); dir && *dir) candidates.push_back(fs::path(dir) / platform / name);
	const fs::path exe = files::executable_dir();
	candidates.push_back(exe / "remote" / platform / name);
	candidates.push_back(exe.parent_path() / "Resources" / "remote" / platform / name); // macOS .app
	candidates.push_back(exe.parent_path() / "dist" / "remote" / platform / name);      // build/ in a source tree
	candidates.push_back(exe.parent_path().parent_path() / "dist" / "remote" / platform / name);
	std::error_code error;
	for (const fs::path& c : candidates) {
		looked.push_back(files::generic(c.lexically_normal()));
		if (fs::is_regular_file(c, error)) return c;
	}
	// the same platform as this editor: its own executable is a server too
	if (!platform.empty() && platform == local_platform_id()) {
		const fs::path self = files::executable_path();
		looked.push_back(files::generic(self) + " (this editor)");
		if (fs::is_regular_file(self, error)) return self;
	}
	return {};
}

std::string ConnectOptions::default_ssh() {
#ifdef _WIN32
	// Windows 10+ ships OpenSSH in System32 (not always on a GUI program's PATH)
	if (const char* root = std::getenv("SystemRoot"); root && *root) {
		const fs::path ssh = fs::path(root) / "System32" / "OpenSSH" / "ssh.exe";
		std::error_code error;
		if (fs::is_regular_file(ssh, error)) return files::generic(ssh);
	}
	return "ssh.exe";
#else
	return "ssh";
#endif
}

ConnectOptions ConnectOptions::from_environment() {
	ConnectOptions o;
	if (const char* t = std::getenv("CUSTOM_EDITOR_REMOTE_TRANSPORT"); t && *t) o.transport = split_command(t);
	o.find_binary = &locate_server_binary;
	return o;
}

// ---------------------------------------------------------------------------
//  One attempt: a transport process and its channel
// ---------------------------------------------------------------------------

struct Connection::Attempt {
	enum class Phase { Starting, Installing, Handshake, Ready, Failed, Exited };
	Phase phase = Phase::Starting; // under Connection::mutex_
	bool exited = false;
	bool fatal = false, reinstall = false;
	std::string error;
	std::string pre;      // stdout before the server's marker line
	size_t scanned = 0;   // how far `pre` was looked at for whole lines
	bool started = false; // the marker was seen: stdout is frames now
	std::string err_tail; // the last bytes of stderr (ssh's messages)
	std::mutex err_mutex;
	ServerInfo info;
	std::shared_ptr<Channel> channel;
	std::unique_ptr<Process> process;
	std::thread uploader;
	// frames go out through one writer thread: a caller never waits on the pipe
	std::mutex out_mutex;
	std::condition_variable out_cv;
	std::deque<std::string> out;
	bool out_quit = false;
	std::thread writer;

	bool push(std::string frame) {
		{
			std::lock_guard lock(out_mutex);
			if (out_quit) return false;
			out.push_back(std::move(frame));
		}
		out_cv.notify_one();
		return true;
	}
	void stop() {
		{
			std::lock_guard lock(out_mutex);
			out_quit = true;
		}
		out_cv.notify_all();
		if (process) process->terminate();
	}
	~Attempt() {
		stop();
		if (channel) channel->close({ "DISCONNECTED", "the connection was closed" });
		if (writer.joinable()) writer.join();
		if (uploader.joinable()) uploader.join();
		process.reset(); // joins its readers
	}
};

Connection::Connection(Target target, ConnectOptions options) : target_(std::move(target)), options_(std::move(options)) {
	if (!options_.find_binary) options_.find_binary = &locate_server_binary;
}

std::shared_ptr<Connection> Connection::create(Target target, ConnectOptions options) {
	return std::shared_ptr<Connection>(new Connection(std::move(target), std::move(options)));
}

Connection::~Connection() { disconnect(); }

const char* Connection::state_name(State s) {
	switch (s) {
	case State::Disconnected: return "disconnected";
	case State::Connecting: return "connecting";
	case State::Installing: return "installing";
	case State::Connected: return "connected";
	case State::Reconnecting: return "reconnecting";
	case State::Error: return "error";
	}
	return "";
}

std::string Connection::server_dir_expr(std::string_view dir) {
	const std::string fallback = "$HOME/.custom-editor-server";
	while (!dir.empty() && (dir.back() == '/' || dir.back() == ' ')) dir.remove_suffix(1);
	if (dir.empty()) return fallback;
	for (char c : dir)
		if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '/' || c == '.' || c == '-' || c == '_' || c == '~' || c == '$' || c == '+'))
			return fallback;
	std::string out(dir);
	if (out == "~") out = "$HOME";
	else if (out.rfind("~/", 0) == 0) out = "$HOME" + out.substr(1);
	if (out.front() != '/' && out.rfind("$HOME", 0) != 0) out = "$HOME/" + out; // relative: from the home
	// only $HOME may be expanded
	for (size_t at = out.find('$'); at != std::string::npos; at = out.find('$', at + 1))
		if (out.compare(at, 5, "$HOME") != 0) return fallback;
	return out;
}

std::string Connection::bootstrap_script(std::string_view version, bool force, int keep_minutes, std::string_view server_dir) {
	std::string v;
	for (char c : version) v += (std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '_' || c == '+') ? c : '_';
	if (v.empty()) v = "dev";
	// no single quote anywhere: the script goes to ssh as sh -c '<script>'
	return std::format(
		"d=\"{}/{}\"; b=\"$d/custom_editor\"; "
		"if [ {} = 1 ] || [ ! -x \"$b\" ]; then "
		"echo \"{} $(uname -s) $(uname -m)\"; "
		"read n || exit 3; [ \"$n\" -gt 0 ] 2>/dev/null || exit 4; "
		"mkdir -p \"$d\" && head -c \"$n\" > \"$b.part\" && [ \"$(wc -c < \"$b.part\" | tr -d \" \")\" = \"$n\" ] && "
		"chmod 755 \"$b.part\" && mv -f \"$b.part\" \"$b\" || {{ echo \"{}\"; rm -f \"$b.part\"; exit 5; }}; "
		"fi; exec \"$b\" --remote-server{}",
		server_dir_expr(server_dir), v, force ? 1 : 0, kInstallMarker, kInstallFailedMarker, keep_minutes > 0 ? std::format(" --persist={}", keep_minutes) : std::string());
}

std::vector<std::string> Connection::transport_argv(bool force) const {
	const std::string script = bootstrap_script(options_.version, force, options_.keep_minutes, options_.server_dir);
	std::vector<std::string> argv;
	if (!options_.transport.empty()) {
		argv = options_.transport;
		argv.push_back(script);
		return argv;
	}
	if (target_.kind == Target::Kind::Wsl) return { "wsl.exe", "-d", target_.distro, "-e", "sh", "-c", script };
	// a Dev Container: the server runs in it through `docker exec -i` (on this computer, or on the
	// SSH host whose docker runs it: the same command through ssh)
	std::vector<std::string> docker;
	if (target_.kind == Target::Kind::Container) {
		docker = devcontainer::exec_transport(options_.docker, target_.container, options_.container_user, options_.container_env, script);
		if (target_.host.empty()) return docker;
	}
	argv = { options_.ssh.empty() ? std::string("ssh") : options_.ssh, "-T", "-o", "BatchMode=yes", "-o", "ServerAliveInterval=15", "-o",
		"ServerAliveCountMax=3", "-o", "ConnectTimeout=15" };
	if (target_.port > 0) {
		argv.push_back("-p");
		argv.push_back(std::to_string(target_.port));
	}
#ifndef _WIN32
	if (options_.control_master && !options_.control_dir.empty()) {
		argv.insert(argv.end(), { "-o", "ControlMaster=auto", "-o", "ControlPath=" + files::generic(options_.control_dir / "cm-%C"), "-o",
									"ControlPersist=600" });
	}
#endif
	// [remote] ssh_args (options only: what is not one is left out, never a host or a command)
	for (const std::string& a : options_.ssh_args)
		if (!a.empty() && (a.front() == '-' || (!argv.empty() && argv.back().size() == 2 && argv.back().front() == '-'))) argv.push_back(a);
	argv.push_back("--");
	argv.push_back(target_.ssh_destination());
	argv.push_back(docker.empty() ? "sh -c '" + script + "'" : devcontainer::shell_join(docker));
	return argv;
}

// ---------------------------------------------------------------------------
//  State
// ---------------------------------------------------------------------------

Connection::State Connection::state() const {
	std::lock_guard lock(mutex_);
	return state_;
}

std::string Connection::detail() const {
	std::lock_guard lock(mutex_);
	return detail_;
}

ServerInfo Connection::info() const {
	std::lock_guard lock(mutex_);
	return info_;
}

int Connection::generation() const {
	std::lock_guard lock(mutex_);
	return generation_;
}

int Connection::add_listener(std::function<void(State, const std::string&)> listener) {
	std::lock_guard lock(mutex_);
	listeners_.emplace_back(++next_listener_, std::move(listener));
	return next_listener_;
}

void Connection::remove_listener(int token) {
	std::lock_guard lock(mutex_);
	std::erase_if(listeners_, [&](const auto& l) { return l.first == token; });
}

void Connection::set_state(State state, std::string detail) {
	std::vector<std::function<void(State, const std::string&)>> listeners;
	{
		std::lock_guard lock(mutex_);
		if (state_ == state && detail_ == detail) return;
		state_ = state;
		detail_ = detail;
		for (const auto& l : listeners_) listeners.push_back(l.second);
	}
	static const bool debug = std::getenv("CUSTOM_EDITOR_REMOTE_DEBUG") != nullptr;
	if (debug)
		std::fprintf(stderr, "[%.3f] remote %s: %s %s\n",
			std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(), target_.key().c_str(), state_name(state), detail.c_str());
	for (const auto& l : listeners) l(state, detail);
}

std::shared_ptr<Channel> Connection::channel() const {
	std::lock_guard lock(mutex_);
	if (state_ != State::Connected || !live_) return nullptr;
	return live_->channel;
}

bool Connection::wait_or_stop(std::chrono::milliseconds delay) {
	std::unique_lock lock(mutex_);
	cv_.wait_for(lock, delay, [this] { return stop_ || retry_; });
	retry_ = false;
	return !stop_;
}

void Connection::retry_now() {
	{
		std::lock_guard lock(mutex_);
		retry_ = true;
	}
	cv_.notify_all();
}

// ---------------------------------------------------------------------------
//  Connecting
// ---------------------------------------------------------------------------

void Connection::connect() {
	std::thread old;
	{
		std::lock_guard lock(mutex_);
		if (state_ == State::Connecting || state_ == State::Installing || state_ == State::Connected || state_ == State::Reconnecting) return;
		old = std::move(worker_);
		stop_ = false;
	}
	if (old.joinable()) old.join(); // a worker that ended in Error
	set_state(State::Connecting, "Connecting to " + target_.label() + "…");
	std::lock_guard lock(mutex_);
	worker_ = std::thread([this] { run(); });
}

void Connection::disconnect() {
	std::thread worker;
	std::shared_ptr<Attempt> live;
	{
		std::lock_guard lock(mutex_);
		stop_ = true;
		worker = std::move(worker_);
		live = live_;
	}
	cv_.notify_all();
	if (live) live->stop();
	if (worker.joinable()) {
		if (worker.get_id() == std::this_thread::get_id()) worker.detach();
		else worker.join();
	}
	{
		// the last attempt goes now (not under the lock, nor in the next connect's)
		std::shared_ptr<Attempt> gone;
		{
			std::lock_guard lock(mutex_);
			if (!worker.joinable()) gone = std::move(live_);
		}
	}
	set_state(State::Disconnected, "");
}

void Connection::reinstall() {
	disconnect();
	{
		std::lock_guard lock(mutex_);
		force_next_ = true;
	}
	connect();
}

void Connection::drop_transport_for_test() {
	std::shared_ptr<Attempt> live;
	{
		std::lock_guard lock(mutex_);
		live = live_;
	}
	if (live && live->process) live->process->terminate();
}

void Connection::run() {
	int failures = 0;
	bool reconnecting = false;
	auto backoff = options_.first_backoff;
	for (;;) {
		{
			std::lock_guard lock(mutex_);
			if (stop_) return;
		}
		if (reconnecting) set_state(State::Reconnecting, std::format("Reconnecting to {} (attempt {})…", target_.label(), failures + 1));
		std::string error;
		bool force = false;
		{
			std::lock_guard lock(mutex_);
			force = std::exchange(force_next_, false);
		}
		Outcome outcome = attempt(force, error);
		if (outcome == Outcome::Reinstall) outcome = attempt(true, error);
		if (outcome == Outcome::Reinstall) {
			outcome = Outcome::Fatal;
			error = "the server on " + target_.label() + " does not speak this editor's protocol, even after reinstalling it";
		}
		if (outcome == Outcome::Stopped) return;
		if (outcome == Outcome::Ok) {
			failures = 0;
			backoff = options_.first_backoff;
			const ServerInfo info = this->info();
			set_state(State::Connected, std::format("{} · {}-{} · server {}", target_.label(), info.os, info.arch, info.version));
			// connected: nothing to do until the transport ends (no polling)
			std::shared_ptr<Attempt> live;
			{
				std::unique_lock lock(mutex_);
				live = live_;
				cv_.wait(lock, [&] { return stop_ || live->exited; });
				if (stop_) return;
				// the attempt goes; its requests already failed with DISCONNECTED
				live_.reset();
			}
			live.reset();
			reconnecting = true;
			set_state(State::Reconnecting, "Connection to " + target_.label() + " lost; reconnecting…");
			if (!wait_or_stop(backoff)) return;
			continue;
		}
		if (outcome == Outcome::Fatal || !reconnecting) {
			set_state(State::Error, error);
			return;
		}
		if (++failures >= options_.max_reconnects) {
			set_state(State::Error, std::format("Gave up after {} attempts: {}", failures, error));
			return;
		}
		if (!wait_or_stop(backoff)) return;
		backoff = std::min(options_.max_backoff, backoff * 2);
	}
}

namespace {

// the last non-empty line of ssh's stderr
std::string last_line(std::string_view text) {
	while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) text.remove_suffix(1);
	const size_t nl = text.find_last_of('\n');
	return std::string(nl == std::string_view::npos ? text : text.substr(nl + 1));
}

bool contains(std::string_view text, std::string_view what) { return text.find(what) != std::string_view::npos; }

} // namespace

Connection::Outcome Connection::attempt(bool force, std::string& error) {
	auto at = std::make_shared<Attempt>();
	Attempt* a = at.get();
	a->channel = std::make_shared<Channel>([a](std::string frame) { return a->push(std::move(frame)); });
	std::shared_ptr<Attempt> previous; // released outside the lock: its threads take it as they end
	{
		std::lock_guard lock(mutex_);
		if (stop_) return Outcome::Stopped;
		if (on_notification_) a->channel->on_notification(on_notification_);
		previous = std::exchange(live_, at); // stop() reaches it while it starts
	}
	previous.reset();
	auto fail = [this, a](std::string message, bool fatal) {
		{
			std::lock_guard lock(mutex_);
			if (a->phase == Attempt::Phase::Ready || a->phase == Attempt::Phase::Failed) return;
			a->phase = Attempt::Phase::Failed;
			a->error = std::move(message);
			a->fatal = fatal;
		}
		cv_.notify_all();
	};
	auto on_line = [this, a, fail](std::string_view line) {
		if (line.rfind(kInstallMarker, 0) == 0) {
			// "#CUSTOM-EDITOR-NEED-INSTALL Linux x86_64": upload the binary on this same stdin
			const std::vector<std::string> words = split_command(line.substr(kInstallMarker.size()));
			const std::string platform = words.size() >= 2 ? platform_id(words[0], words[1]) : std::string();
			{
				std::lock_guard lock(mutex_);
				a->phase = Attempt::Phase::Installing;
			}
			cv_.notify_all();
			set_state(State::Installing, std::format("Installing the server on {} ({})…", target_.label(), platform.empty() ? std::string(line) : platform));
			a->uploader = std::thread([this, a, fail, platform, words] {
				std::vector<std::string> looked;
				const fs::path binary = platform.empty() ? fs::path() : options_.find_binary(platform, looked);
				std::string data;
				if (binary.empty() || !files::read(binary, data) || data.empty()) {
					a->process->write("0\n");
					std::string where;
					for (const std::string& l : looked) where += "\n  " + l;
					fail(platform.empty() ? std::format("{} runs {}, which remote development does not support: the server runs on Linux "
														"(x86_64, arm64) and macOS (arm64, x86_64) hosts",
												target_.label(), words.empty() ? std::string("an unknown system") : words[0] + " " + (words.size() > 1 ? words[1] : ""))
										  : std::format("No server binary for {} ({}). Expected one of:{}\nBuild it on a {} machine with "
														"scripts/package_remote_server.sh (it makes dist/remote/{}/custom_editor, which runs as "
														"custom_editor --remote-server).",
												platform, target_.label(), where, platform, platform),
						true);
					return;
				}
				std::string payload = std::to_string(data.size()) + "\n";
				payload += data;
				a->process->write(payload);
			});
			return;
		}
		if (line.rfind(kInstallFailedMarker, 0) == 0) fail("Installing the server on " + target_.label() + " failed (is its home folder writable, with room left?)", true);
	};
	auto on_output = [this, a, on_line](std::string_view chunk) {
		if (a->started) {
			a->channel->feed(chunk);
			return;
		}
		a->pre.append(chunk);
		for (;;) {
			const size_t nl = a->pre.find('\n', a->scanned);
			if (nl == std::string::npos) break;
			std::string_view line(a->pre.data() + a->scanned, nl - a->scanned);
			if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
			a->scanned = nl + 1;
			if (line.rfind(kServerMarker, 0) == 0) {
				a->started = true;
				const std::string rest = a->pre.substr(a->scanned);
				a->pre.clear();
				{
					std::lock_guard lock(mutex_);
					a->phase = Attempt::Phase::Handshake;
				}
				Json params = Json::object({ { "protocol", kProtocolVersion }, { "client_version", options_.version } });
				a->channel->request("initialize", std::move(params), {}, [this, a](Reply reply) {
					std::lock_guard lock(mutex_);
					if (a->phase != Attempt::Phase::Handshake) return;
					if (!reply.ok()) {
						a->phase = Attempt::Phase::Failed;
						a->error = "The server did not answer: " + reply.error->message;
					} else {
						const Json& r = reply.result;
						a->info = { r["protocol"].as_int(), r["version"].as_string(), r["os"].as_string(), r["arch"].as_string(), r["home"].as_string(),
							r["user"].as_string(), r["hostname"].as_string(), static_cast<long>(r["pid"].as_number()),
							r["exe"].as_string(), r["ipc"].as_string() };
						a->info.persist = r["persist"].as_bool();
						a->info.keep_minutes = r["keep_minutes"].as_int();
						a->info.exe_size = static_cast<uint64_t>(r["exe_size"].as_number());
						// the same protocol from another version: it works; the editor offers to update it
						// (a silent reinstall would end the terminals a persistent server keeps)
						if (a->info.protocol == kProtocolVersion && a->info.version != options_.version) {
							a->info.stale = true;
							a->info.stale_why = std::format("the server on the host is {}, this editor {}", a->info.version, options_.version);
						}
						if (a->info.protocol != kProtocolVersion) {
							a->phase = Attempt::Phase::Failed;
							a->reinstall = true;
							a->error = std::format("server version {} (protocol {}), editor {} (protocol {})", a->info.version, a->info.protocol,
								options_.version, kProtocolVersion);
						} else {
							a->phase = Attempt::Phase::Ready;
						}
					}
					cv_.notify_all();
				});
				if (!rest.empty()) a->channel->feed(rest);
				return;
			}
			on_line(line);
		}
		if (a->pre.size() > (1u << 20)) a->pre.erase(0, a->scanned), a->scanned = 0; // a chatty login: keep the tail
	};
	auto on_stderr = [a](std::string_view chunk) {
		std::lock_guard lock(a->err_mutex);
		a->err_tail.append(chunk);
		if (a->err_tail.size() > 8192) a->err_tail.erase(0, a->err_tail.size() - 8192);
	};
	auto on_exit = [this, a](int code) {
		a->channel->close({ "DISCONNECTED", "the connection to " + target_.label() + " was lost" });
		{
			std::lock_guard lock(mutex_);
			a->exited = true;
			if (a->phase != Attempt::Phase::Ready && a->phase != Attempt::Phase::Failed) {
				a->phase = Attempt::Phase::Exited;
				a->error = std::format("exit code {}", code);
			}
		}
		cv_.notify_all();
	};
	const std::vector<std::string> argv = transport_argv(force);
	a->process = Process::spawn(argv, files::home(), on_output, on_exit, {}, on_stderr);
	if (!a->process) {
		std::lock_guard lock(mutex_);
		live_.reset();
		error = std::format("Cannot run {}: {}", argv.front(),
			argv.front().find("ssh") != std::string::npos ? "is OpenSSH installed and in PATH? (Settings › Remote: the ssh program)"
			: argv.front() == "wsl.exe"                 ? "is WSL installed?"
			: argv.front() == options_.docker           ? "is Docker installed and in PATH?"
														: "not found");
		return Outcome::Fatal;
	}
	a->writer = std::thread([a] {
		for (;;) {
			std::string frame;
			{
				std::unique_lock lock(a->out_mutex);
				a->out_cv.wait(lock, [a] { return a->out_quit || !a->out.empty(); });
				if (a->out.empty()) return;
				frame = std::move(a->out.front());
				a->out.pop_front();
			}
			if (!a->process->write(frame)) return;
		}
	});

	// wait for the handshake, the end, a failure, or the time limit (longer while installing)
	std::unique_lock lock(mutex_);
	auto deadline = std::chrono::steady_clock::now() + options_.connect_timeout;
	bool installing = false;
	for (;;) {
		cv_.wait_until(lock, deadline, [&] {
			return stop_ || a->phase == Attempt::Phase::Ready || a->phase == Attempt::Phase::Failed || a->phase == Attempt::Phase::Exited ||
				(a->phase == Attempt::Phase::Installing && !installing);
		});
		if (a->phase == Attempt::Phase::Installing && !installing) {
			installing = true;
			deadline = std::chrono::steady_clock::now() + options_.install_timeout;
			continue;
		}
		break;
	}
	if (stop_) {
		live_.reset();
		lock.unlock();
		return Outcome::Stopped;
	}
	if (a->phase == Attempt::Phase::Ready && !a->exited) {
		info_ = a->info;
		++generation_;
		return Outcome::Ok; // live_ stays: its channel is the connection's
	}
	const bool timed_out = a->phase != Attempt::Phase::Failed && a->phase != Attempt::Phase::Exited && a->phase != Attempt::Phase::Ready;
	const bool reinstall = a->reinstall, fatal = a->fatal;
	std::string message = a->error;
	live_.reset();
	lock.unlock();
	a->stop();
	std::string tail;
	{
		std::lock_guard err_lock(a->err_mutex);
		tail = last_line(a->err_tail);
	}
	at.reset(); // joins the transport's threads
	if (reinstall) {
		error = message;
		return Outcome::Reinstall;
	}
	if (timed_out) {
		error = std::format("{} did not answer within {} s{}", target_.label(),
			std::chrono::duration_cast<std::chrono::seconds>(installing ? options_.install_timeout : options_.connect_timeout).count(),
			tail.empty() ? "" : ": " + tail);
		return Outcome::Failed;
	}
	if (fatal) {
		error = message;
		return Outcome::Fatal;
	}
	// what ssh said explains it better than an exit code
	if (!tail.empty()) {
		error = tail;
		if (contains(tail, "Permission denied") || contains(tail, "publickey")) {
			error += "\nThe editor never asks for passwords: load a key into the agent (ssh-add) or set IdentityFile in ~/.ssh/config.";
			return Outcome::Fatal;
		}
		if (contains(tail, "Host key verification failed") || contains(tail, "REMOTE HOST IDENTIFICATION")) {
			error += "\nConnect once with ssh in a terminal to accept the host key.";
			return Outcome::Fatal;
		}
		if (contains(tail, "No such container") || contains(tail, "is not running") || contains(tail, "Cannot connect to the Docker daemon")) {
			error += "\nThe container is not there or stopped: Dev Containers: Reopen in Container (or Rebuild Container) starts it again.";
			return Outcome::Fatal;
		}
		if (contains(tail, "Could not resolve hostname") || contains(tail, "Bad configuration") || contains(tail, "not found") ||
			contains(tail, "No such file"))
			return Outcome::Fatal;
		return Outcome::Failed; // refused, timed out, reset: worth another try
	}
	error = std::format("The connection to {} ended before the server started ({})", target_.label(), message);
	return Outcome::Failed;
}

// ---------------------------------------------------------------------------
//  The protocol through the live channel
// ---------------------------------------------------------------------------

uint64_t Connection::request(const std::string& method, Json params, std::string body, Channel::Done done, Channel::Progress progress) {
	if (std::shared_ptr<Channel> c = channel()) return c->request(method, std::move(params), std::move(body), std::move(done), std::move(progress));
	if (done) done({ {}, {}, Error{ "DISCONNECTED", "not connected to " + target_.label() } });
	return 0;
}

Reply Connection::call(const std::string& method, Json params, std::string body, std::chrono::milliseconds timeout) {
	if (std::shared_ptr<Channel> c = channel()) return c->call(method, std::move(params), std::move(body), timeout);
	return { {}, {}, Error{ "DISCONNECTED", "not connected to " + target_.label() } };
}

std::optional<std::chrono::milliseconds> Connection::ping(std::chrono::milliseconds timeout) {
	const auto start = std::chrono::steady_clock::now();
	const Reply r = call("ping", Json::object(), {}, timeout);
	if (!r.ok()) return std::nullopt;
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
}

void Connection::cancel(uint64_t id) {
	if (std::shared_ptr<Channel> c = channel()) c->cancel(id);
}

bool Connection::notify(const std::string& method, Json params, std::string_view body) {
	std::shared_ptr<Channel> c = channel();
	return c && c->notify(method, std::move(params), body);
}

void Connection::set_stream(uint64_t stream, Channel::StreamFn fn) {
	if (std::shared_ptr<Channel> c = channel()) c->set_stream(stream, std::move(fn));
	else if (fn) fn({}, true);
}

void Connection::drop_stream(uint64_t stream) {
	if (std::shared_ptr<Channel> c = channel()) c->drop_stream(stream);
}

void Connection::on_notification(Channel::NotifyFn fn) {
	std::lock_guard lock(mutex_);
	on_notification_ = fn;
	if (live_ && live_->channel) live_->channel->on_notification(std::move(fn));
}

} // namespace ed::remote
