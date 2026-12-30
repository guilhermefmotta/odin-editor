#include "plugins/native_plugin.hpp"

#include "core/files.hpp"
#include "core/process.hpp"

#include <algorithm>
#include <cctype>
#include <condition_variable>
#include <format>

namespace ed::plugins {

// ---------------------------------------------------------------------------
//  Platforms
// ---------------------------------------------------------------------------

namespace {

bool iequal(std::string_view a, std::string_view b) {
	return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
		return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
	});
}

std::string_view trim(std::string_view s) {
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
	return s;
}

} // namespace

std::string native_platform(std::string_view os, std::string_view arch) {
	os = trim(os);
	arch = trim(arch);
	std::string o, a;
	if (iequal(os, "darwin") || iequal(os, "macos") || iequal(os, "mac")) o = "macos";
	else if (iequal(os, "linux")) o = "linux";
	else if (iequal(os, "windows") || iequal(os, "win32") || iequal(os, "win")) o = "windows";
	else if (iequal(os, "freebsd")) o = "freebsd";
	if (iequal(arch, "x86_64") || iequal(arch, "amd64") || iequal(arch, "x64")) a = "x86_64";
	else if (iequal(arch, "arm64") || iequal(arch, "aarch64")) a = "arm64";
	if (o.empty() || a.empty()) return {};
	return o + "-" + a;
}

std::string native_platform() {
#if defined(__APPLE__)
	const char* os = "macos";
#elif defined(_WIN32)
	const char* os = "windows";
#elif defined(__linux__)
	const char* os = "linux";
#else
	const char* os = "unknown";
#endif
#if defined(__aarch64__) || defined(_M_ARM64)
	const char* arch = "arm64";
#else
	const char* arch = "x86_64";
#endif
	return native_platform(os, arch);
}

std::vector<std::string> platform_candidates(const std::string& platform) {
	std::vector<std::string> out = { platform };
	if (platform.starts_with("macos-")) out.push_back("macos-universal");
	if (platform == "macos-arm64") out.push_back("macos-x86_64"); // Rosetta 2
	if (platform == "windows-arm64") out.push_back("windows-x86_64"); // x64 emulation
	return out;
}

NativeMap native_map(const Json& manifest) {
	NativeMap out;
	for (const auto& [key, value] : manifest["native"].members())
		if (value.is_string() && !value.as_string().empty()) out.emplace_back(key, value.as_string());
	return out;
}

NativeResolution resolve_native(const NativeMap& map, const std::string& platform, const fs::path& plugin_dir, bool check_file) {
	NativeResolution r;
	if (map.empty()) {
		r.error = "the plugin has no native program";
		return r;
	}
	const auto candidates = platform_candidates(platform);
	auto hit = map.end();
	for (const std::string& c : candidates) {
		hit = std::find_if(map.begin(), map.end(), [&](const auto& entry) { return iequal(entry.first, c); });
		if (hit != map.end()) break;
	}
	if (hit == map.end()) {
		std::string have;
		for (const auto& [key, value] : map) have += (have.empty() ? "" : ", ") + key;
		r.error = std::format("no build for {} (it has {})", platform.empty() ? std::string("this platform") : platform, have);
		return r;
	}
	r.platform = hit->first;
	r.relative = hit->second;
	std::string rel = hit->second;
	std::replace(rel.begin(), rel.end(), '\\', '/');
	const fs::path p = fs::path(rel).lexically_normal();
	if (rel.starts_with("/") || (rel.size() > 1 && rel[1] == ':') || p.is_absolute() || p.has_root_name() || (!p.empty() && *p.begin() == "..")) {
		r.error = std::format("the program of {} ({}) is outside the plugin's folder", r.platform, hit->second);
		return r;
	}
	r.exe = (plugin_dir / p).lexically_normal();
	if (check_file) {
		std::error_code ec;
		if (!fs::is_regular_file(r.exe, ec)) {
			r.error = std::format("the program of {} is missing: {}", r.platform, files::generic(r.exe));
			r.exe.clear();
		}
	}
	return r;
}

bool native_allowed(const std::vector<std::string>& declared, const std::vector<std::string>& granted, std::string& why) {
	const auto has = [](const std::vector<std::string>& list) { return std::find(list.begin(), list.end(), kNativePermission) != list.end(); };
	if (!has(declared)) {
		why = "the plugin does not declare the \"native\" permission";
		return false;
	}
	if (!has(granted)) {
		why = "running this plugin's native code was not allowed";
		return false;
	}
	return true;
}

std::string native_approval_text(const std::string& name, const std::string& publisher, const std::string& platform, const std::string& relative) {
	return std::format("{} runs a program of its own on this computer ({}: {}). Native code is not sandboxed: it can do "
					   "anything you can. Allow it only if you trust {}.",
		name, platform, relative, publisher.empty() ? std::string("its publisher") : publisher);
}

// ---------------------------------------------------------------------------
//  Crash policy
// ---------------------------------------------------------------------------

bool RestartPolicy::on_crash(Clock::time_point now) {
	while (!crashes.empty() && now - crashes.front() > window) crashes.pop_front();
	crashes.push_back(now);
	return static_cast<int>(crashes.size()) <= max_restarts;
}

std::chrono::milliseconds RestartPolicy::backoff(int n) { return std::chrono::milliseconds(200 << std::clamp(n - 1, 0, 5)); }

// ---------------------------------------------------------------------------
//  JSON-RPC
// ---------------------------------------------------------------------------

std::string RpcPeer::encode_request(long long id, const std::string& method, const Json& params) {
	return Json::object({ { "jsonrpc", "2.0" }, { "id", id }, { "method", method }, { "params", params } }).dump();
}

std::string RpcPeer::encode_notification(const std::string& method, const Json& params) {
	return Json::object({ { "jsonrpc", "2.0" }, { "method", method }, { "params", params } }).dump();
}

std::string RpcPeer::encode_response(const Json& id, const RpcResult& result) {
	Json out = Json::object({ { "jsonrpc", "2.0" }, { "id", id } });
	if (result.ok()) out.set("result", result.result);
	else out.set("error", Json::object({ { "code", result.error->code }, { "message", result.error->message } }));
	return out.dump();
}

void RpcPeer::feed(std::string_view chunk) {
	std::vector<std::string> lines;
	{
		std::lock_guard lock(mutex_);
		buffer_.append(chunk);
		size_t start = 0;
		for (size_t nl; (nl = buffer_.find('\n', start)) != std::string::npos; start = nl + 1) lines.emplace_back(buffer_, start, nl - start);
		buffer_.erase(0, start);
	}
	for (std::string& line : lines) {
		if (!line.empty() && line.back() == '\r') line.pop_back();
		if (!line.empty()) handle_line(line);
	}
}

void RpcPeer::handle_line(std::string_view line) {
	std::optional<Json> message = Json::parse(line);
	if (!message || !message->is_object()) {
		std::lock_guard lock(mutex_);
		++bad_lines_;
		return;
	}
	const Json& m = *message;
	const Json& id = m["id"];
	if (m["method"].is_string()) {
		const std::string method = m["method"].as_string();
		if (id.is_null()) {
			if (on_notification_) on_notification_(method, m["params"]);
			return;
		}
		if (!on_request_) {
			if (send_) send_(encode_response(id, RpcResult::failure(kRpcMethodNotFound, method + " is not handled here")));
			return;
		}
		auto once = std::make_shared<std::atomic<bool>>(false);
		++*serving_;
		on_request_(method, m["params"], [send = send_, id, once, serving = serving_](RpcResult result) {
			if (once->exchange(true)) return;
			--*serving;
			if (send) send(encode_response(id, result));
		});
		return;
	}
	// a response
	if (!id.is_number()) {
		std::lock_guard lock(mutex_);
		++bad_lines_;
		return;
	}
	Reply done;
	{
		std::lock_guard lock(mutex_);
		auto it = pending_.find(static_cast<long long>(id.as_number()));
		if (it == pending_.end()) return; // expired, or not ours
		done = std::move(it->second.done);
		pending_.erase(it);
	}
	if (!done) return;
	if (m.has("error") && !m["error"].is_null()) {
		const Json& e = m["error"];
		// G3 objects, and the plain strings of core/ipc
		if (e.is_string()) done(RpcResult::failure(kRpcInternal, e.as_string()));
		else done(RpcResult::failure(e["code"].as_int(kRpcInternal), e["message"].as_string_or("error")));
	} else {
		done(RpcResult::success(m["result"]));
	}
}

long long RpcPeer::request(const std::string& method, Json params, Reply done, std::chrono::milliseconds timeout) {
	long long id;
	{
		std::lock_guard lock(mutex_);
		id = next_id_++;
		Pending p{ std::move(done), timeout.count() > 0 ? Clock::now() + timeout : Clock::time_point{}, timeout };
		pending_.emplace(id, std::move(p));
	}
	if (!send_ || !send_(encode_request(id, method, params))) {
		Reply failed;
		{
			std::lock_guard lock(mutex_);
			auto it = pending_.find(id);
			if (it != pending_.end()) {
				failed = std::move(it->second.done);
				pending_.erase(it);
			}
		}
		if (failed) failed(RpcResult::failure(kRpcGone, "the plugin is not running"));
	}
	return id;
}

void RpcPeer::notify(const std::string& method, Json params) {
	if (send_) send_(encode_notification(method, params));
}

void RpcPeer::fail_all(int code, const std::string& message) {
	std::map<long long, Pending> all;
	{
		std::lock_guard lock(mutex_);
		all.swap(pending_);
	}
	for (auto& [id, p] : all)
		if (p.done) p.done(RpcResult::failure(code, message));
}

int RpcPeer::expire(Clock::time_point now) {
	std::vector<Reply> late;
	{
		std::lock_guard lock(mutex_);
		if (serving_->load() > 0)
			for (auto& [id, p] : pending_)
				if (p.deadline != Clock::time_point{}) p.deadline = std::max(p.deadline, now + p.timeout);
		for (auto it = pending_.begin(); it != pending_.end();) {
			if (it->second.deadline != Clock::time_point{} && now >= it->second.deadline) {
				late.push_back(std::move(it->second.done));
				it = pending_.erase(it);
			} else {
				++it;
			}
		}
	}
	for (Reply& r : late)
		if (r) r(RpcResult::failure(kRpcTimeout, "the plugin did not answer in time"));
	return static_cast<int>(late.size());
}

size_t RpcPeer::pending() const {
	std::lock_guard lock(mutex_);
	return pending_.size();
}

// ---------------------------------------------------------------------------
//  Local transport
// ---------------------------------------------------------------------------

namespace {

class LocalTransport : public PluginTransport {
public:
	explicit LocalTransport(std::unique_ptr<Process> p) : process_(std::move(p)) {}
	bool write(std::string_view data) override { return process_ && process_->write(data); }
	void kill() override {
		if (process_) process_->kill();
	}
	long long pid() const override { return process_ ? process_->pid() : 0; }

private:
	std::unique_ptr<Process> process_;
};

} // namespace

Spawner local_spawner() {
	return [](const NativeSpec& spec, TransportCallbacks cb, std::string& error) -> std::unique_ptr<PluginTransport> {
		if (spec.argv.empty()) {
			error = "no program";
			return nullptr;
		}
		std::vector<std::string> env = spec.env;
		env.push_back("ODIN_PLUGIN_ID=" + spec.id);
		env.push_back("ODIN_PLUGIN_DIR=" + spec.dir);
		auto process = Process::spawn_tree(spec.argv, fs::path(spec.cwd.empty() ? spec.dir : spec.cwd), std::move(cb.on_stdout), std::move(cb.on_exit), env,
			cb.on_stderr ? std::move(cb.on_stderr) : [](std::string_view) {});
		if (!process) {
			error = "cannot start " + spec.argv.front();
			return nullptr;
		}
		return std::make_unique<LocalTransport>(std::move(process));
	};
}

// ---------------------------------------------------------------------------
//  NativePlugin
// ---------------------------------------------------------------------------

const char* to_string(NativeState state) {
	switch (state) {
	case NativeState::Stopped: return "stopped";
	case NativeState::Starting: return "starting";
	case NativeState::Running: return "running";
	case NativeState::Restarting: return "restarting";
	case NativeState::Disabled: return "disabled";
	}
	return "?";
}

std::shared_ptr<NativePlugin> NativePlugin::create(NativeSpec spec, Callbacks callbacks, Spawner spawner, Options options) {
	std::shared_ptr<NativePlugin> p(new NativePlugin(std::move(spec), std::move(callbacks), std::move(spawner), std::move(options)));
	std::weak_ptr<NativePlugin> weak = p;
	p->watchdog_ = std::thread([weak] {
		for (;;) {
			std::shared_ptr<NativePlugin> self = weak.lock();
			if (!self) return;
			{
				std::unique_lock lock(self->mutex_);
				if (self->closed_) return;
				self->wake_.wait_for(lock, std::chrono::milliseconds(100));
				if (self->closed_) return;
			}
			self->watchdog();
		}
	});
	return p;
}

NativePlugin::NativePlugin(NativeSpec spec, Callbacks callbacks, Spawner spawner, Options options)
	: spec_(std::move(spec)), callbacks_(std::move(callbacks)), spawner_(std::move(spawner)), options_(std::move(options)) {}

NativePlugin::~NativePlugin() {
	std::unique_ptr<PluginTransport> transport;
	std::shared_ptr<RpcPeer> peer;
	{
		std::lock_guard lock(mutex_);
		closed_ = true;
		stopping_ = true;
		++generation_;
		transport = std::move(transport_);
		peer = std::move(peer_);
	}
	wake_.notify_all();
	if (peer) peer->fail_all(kRpcGone, "the plugin was stopped");
	if (transport) transport->kill();
	transport.reset();
	// the watchdog holds a shared_ptr while it runs: the last owner may be that thread itself
	if (watchdog_.joinable()) {
		if (watchdog_.get_id() == std::this_thread::get_id()) watchdog_.detach();
		else watchdog_.join();
	}
	for (std::thread& t : restarters_) {
		if (!t.joinable()) continue;
		if (t.get_id() == std::this_thread::get_id()) t.detach();
		else t.join();
	}
}

void NativePlugin::set_state(NativeState state, const std::string& message) {
	{
		std::lock_guard lock(mutex_);
		state_ = state;
	}
	if (callbacks_.on_state) callbacks_.on_state(state, message);
}

NativeState NativePlugin::state() const {
	std::lock_guard lock(mutex_);
	return state_;
}

int NativePlugin::restarts() const {
	std::lock_guard lock(mutex_);
	return restarts_;
}

long long NativePlugin::pid() const {
	std::lock_guard lock(mutex_);
	return transport_ ? transport_->pid() : 0;
}

void NativePlugin::reset_policy() {
	std::lock_guard lock(mutex_);
	options_.policy.crashes.clear();
}

bool NativePlugin::spawn_locked(std::string& error, std::unique_lock<std::mutex>& lock) {
	(void)lock;
	const int generation = ++generation_;
	std::weak_ptr<NativePlugin> weak = weak_from_this();
	auto peer = std::make_shared<RpcPeer>([weak, generation](std::string_view line) {
		std::shared_ptr<NativePlugin> self = weak.lock();
		if (!self) return false;
		std::string data(line);
		data += '\n';
		std::lock_guard l(self->mutex_);
		if (self->generation_ != generation || !self->transport_) return false;
		return self->transport_->write(data);
	});
	peer->set_request_handler([weak](const std::string& method, const Json& params, RpcPeer::Reply reply) {
		std::shared_ptr<NativePlugin> self = weak.lock();
		if (!self || !self->callbacks_.on_request) {
			reply(RpcResult::failure(kRpcMethodNotFound, method + " is not available"));
			return;
		}
		self->callbacks_.on_request(method, params, std::move(reply));
	});
	peer->set_notification_handler([weak](const std::string& method, const Json& params) {
		std::shared_ptr<NativePlugin> self = weak.lock();
		if (self && self->callbacks_.on_notification) self->callbacks_.on_notification(method, params);
	});
	TransportCallbacks cb;
	cb.on_stdout = [peer](std::string_view chunk) { peer->feed(chunk); };
	cb.on_stderr = [weak](std::string_view chunk) {
		std::shared_ptr<NativePlugin> self = weak.lock();
		if (self && self->callbacks_.on_stderr) self->callbacks_.on_stderr(chunk);
	};
	cb.on_exit = [weak, generation](int code) {
		if (std::shared_ptr<NativePlugin> self = weak.lock()) self->on_exit(generation, code);
	};
	std::unique_ptr<PluginTransport> transport = spawner_(spec_, std::move(cb), error);
	if (!transport) return false;
	transport_ = std::move(transport);
	peer_ = peer;
	state_ = NativeState::Starting;
	return true;
}

bool NativePlugin::start(std::string& error) {
	std::shared_ptr<RpcPeer> peer;
	{
		std::unique_lock lock(mutex_);
		if (closed_) {
			error = "closed";
			return false;
		}
		if (transport_ && (state_ == NativeState::Running || state_ == NativeState::Starting)) return true;
		stopping_ = false;
		if (!spawn_locked(error, lock)) {
			state_ = NativeState::Stopped;
			return false;
		}
		peer = peer_;
	}
	if (callbacks_.on_state) callbacks_.on_state(NativeState::Starting, {});
	Json load = Json::object({ { "id", spec_.id }, { "dir", spec_.dir }, { "main", "" }, { "granted", Json::array() }, { "settings", spec_.settings } });
	for (const std::string& g : spec_.granted) load.member("granted").push(g);
	std::weak_ptr<NativePlugin> weak = weak_from_this();
	peer->request("plugin.load", std::move(load),
		[weak, peer](RpcResult r) {
			std::shared_ptr<NativePlugin> self = weak.lock();
			if (!self) return;
			{
				std::lock_guard lock(self->mutex_);
				if (self->peer_ != peer) return; // an older process
			}
			if (r.ok()) self->set_state(NativeState::Running, {});
			else if (r.error->code != kRpcGone) {
				// it does not load: stop it (a crash for the policy when it hung)
				const std::string why = r.error->message;
				{
					std::lock_guard lock(self->mutex_);
					if (self->transport_) self->transport_->kill();
				}
				if (self->callbacks_.on_stderr) self->callbacks_.on_stderr("plugin.load failed: " + why + "\n");
			}
		},
		options_.load_timeout);
	return true;
}

void NativePlugin::stop() {
	std::shared_ptr<RpcPeer> peer;
	{
		std::lock_guard lock(mutex_);
		stopping_ = true;
		peer = peer_;
	}
	wake_.notify_all();
	if (peer && state() == NativeState::Running) {
		// a polite unload first, then the process ends either way
		std::weak_ptr<NativePlugin> weak = weak_from_this();
		auto done = std::make_shared<std::atomic<bool>>(false);
		peer->request("plugin.unload", Json::object({ { "id", spec_.id } }), [done](RpcResult) { done->store(true); }, std::chrono::milliseconds(1000));
		for (int i = 0; i < 50 && !done->load(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(20));
	}
	std::unique_ptr<PluginTransport> transport;
	{
		std::lock_guard lock(mutex_);
		++generation_;
		transport = std::move(transport_);
		peer_.reset();
		state_ = NativeState::Stopped;
	}
	if (peer) peer->fail_all(kRpcGone, "the plugin was stopped");
	if (transport) transport->kill();
	transport.reset();
	if (callbacks_.on_state) callbacks_.on_state(NativeState::Stopped, {});
}

void NativePlugin::on_exit(int generation, int code) {
	std::shared_ptr<RpcPeer> peer;
	std::unique_ptr<PluginTransport> dead;
	bool restart = false, disable = false;
	int attempt = 0;
	{
		std::lock_guard lock(mutex_);
		if (generation != generation_ || closed_) return;
		peer = std::move(peer_);
		dead = std::move(transport_); // destroyed by the restarter (not on the thread that reports its end)
		if (stopping_) {
			state_ = NativeState::Stopped;
		} else if (options_.restart && options_.policy.on_crash(RestartPolicy::Clock::now())) {
			restart = true;
			attempt = ++restarts_;
			state_ = NativeState::Restarting;
		} else {
			disable = true;
			state_ = NativeState::Disabled;
		}
	}
	if (peer) peer->fail_all(kRpcGone, std::format("the plugin's program ended (exit code {})", code));
	const std::string name = spec_.name.empty() ? spec_.id : spec_.name;
	if (disable) {
		if (callbacks_.on_state)
			callbacks_.on_state(NativeState::Disabled,
				std::format("{} crashed {} times in {} minutes and was disabled. Restart it in Plugins.", name, options_.policy.max_restarts + 1,
					options_.policy.window.count() / 60));
	} else if (restart) {
		if (callbacks_.on_state) callbacks_.on_state(NativeState::Restarting, std::format("{} crashed (exit code {}); restarting it", name, code));
	} else if (callbacks_.on_state) {
		callbacks_.on_state(NativeState::Stopped, {});
	}
	std::weak_ptr<NativePlugin> weak = weak_from_this();
	std::lock_guard lock(mutex_);
	if (closed_) return;
	std::erase_if(restarters_, [](std::thread& t) { return !t.joinable(); });
	restarters_.emplace_back([weak, restart, attempt, dead = std::shared_ptr<PluginTransport>(std::move(dead))]() mutable {
		dead.reset(); // its pipes and threads, off the reader thread
		if (!restart) return;
		std::shared_ptr<NativePlugin> self = weak.lock();
		if (!self) return;
		{
			std::unique_lock lock(self->mutex_);
			self->wake_.wait_for(lock, RestartPolicy::backoff(attempt), [&] { return self->closed_ || self->stopping_; });
			if (self->closed_ || self->stopping_ || self->state_ != NativeState::Restarting) return;
			self->state_ = NativeState::Stopped; // start() spawns again
		}
		std::string error;
		if (!self->start(error)) self->set_state(NativeState::Disabled, "cannot restart: " + error);
	});
}

void NativePlugin::watchdog() {
	std::shared_ptr<RpcPeer> peer;
	{
		std::lock_guard lock(mutex_);
		peer = peer_;
	}
	if (!peer) return;
	if (peer->expire(RpcPeer::Clock::now()) > 0) {
		// a request it did not answer: hung. The process is killed (on_exit applies the crash policy).
		if (callbacks_.on_stderr) callbacks_.on_stderr("the plugin did not answer in time: stopped\n");
		std::lock_guard lock(mutex_);
		if (transport_ && peer_ == peer && !stopping_) transport_->kill();
	}
}

void NativePlugin::request(const std::string& method, Json params, RpcPeer::Reply done, std::chrono::milliseconds timeout) {
	std::shared_ptr<RpcPeer> peer;
	{
		std::lock_guard lock(mutex_);
		peer = peer_;
	}
	if (!peer) {
		done(RpcResult::failure(kRpcGone, "the plugin is not running"));
		return;
	}
	peer->request(method, std::move(params), std::move(done), timeout.count() > 0 ? timeout : options_.request_timeout);
}

void NativePlugin::invoke_command(const std::string& command, Json args, RpcPeer::Reply done) {
	request("command.invoke", Json::object({ { "id", spec_.id }, { "command", command }, { "args", std::move(args) } }), std::move(done));
}

void NativePlugin::call_tool(const std::string& tool, Json args, RpcPeer::Reply done) {
	request("ai.tool.call", Json::object({ { "id", spec_.id }, { "tool", tool }, { "args", std::move(args) } }), std::move(done));
}

void NativePlugin::send_event(const std::string& kind, Json data) {
	std::shared_ptr<RpcPeer> peer;
	{
		std::lock_guard lock(mutex_);
		peer = peer_;
	}
	if (peer) peer->notify("event", Json::object({ { "id", spec_.id }, { "kind", kind }, { "data", std::move(data) } }));
}

} // namespace ed::plugins
