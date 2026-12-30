#include "remote/remote_plugins.hpp"

#include "core/brand.hpp"
#include "core/files.hpp"
#include "remote/routing.hpp"
#include "remote/target.hpp"

#include <algorithm>
#include <atomic>
#include <format>
#include <mutex>
#include <set>
#include <utility>

namespace ed::remote {

std::string server_platform_of(const std::string& native) {
	if (native.starts_with("macos-")) return "darwin-" + native.substr(6);
	return native;
}

std::string native_platform_of(const std::string& server) {
	if (server.starts_with("darwin-")) return "macos-" + server.substr(7);
	return server;
}

fs::path locate_plugin_host_binary(const std::string& platform, std::vector<std::string>& looked) {
	std::vector<fs::path> candidates;
	const std::string name = kPluginHostExe;
	if (const char* dir = brand::env("REMOTE_BINARIES"); dir && *dir) candidates.push_back(fs::path(dir) / platform / name);
	const fs::path exe = files::executable_dir();
	candidates.push_back(exe / "remote" / platform / name);
	candidates.push_back(exe.parent_path() / "Resources" / "remote" / platform / name); // macOS .app
	candidates.push_back(exe.parent_path() / "dist" / "remote" / platform / name);      // build/ in a source tree
	candidates.push_back(exe.parent_path().parent_path() / "dist" / "remote" / platform / name);
	// the same platform as this editor: the host beside it (Contents/MacOS, the build folder)
	if (!platform.empty() && platform == local_platform_id()) candidates.push_back(exe / name);
	std::error_code error;
	for (const fs::path& c : candidates) {
		looked.push_back(files::generic(c.lexically_normal()));
		if (fs::is_regular_file(c, error)) return c;
	}
	return {};
}

namespace {

std::string parent_of(const std::string& path) {
	const size_t slash = path.find_last_of('/');
	return slash == std::string::npos || slash == 0 ? std::string("/") : path.substr(0, slash);
}

} // namespace

std::string remote_plugin_host_path(const std::string& server_exe) { return parent_of(server_exe) + "/" + kPluginHostExe; }

std::string remote_plugin_dir(const std::string& server_exe, const std::string& id, const std::string& version) {
	return parent_of(server_exe) + "/plugins/" + id + "/" + (version.empty() ? std::string("0") : version);
}

void detect_platform(const std::shared_ptr<Host>& host, std::function<void(Result<std::string>)> done) {
	host->exec({ "uname", "-s", "-m" }, "~", {}, {}, [done = std::move(done)](Result<ExecResult> r) {
		if (!r.ok()) return done(Result<std::string>::failure(*r.error));
		std::string out = r.value.out;
		const size_t space = out.find_first_of(" \t");
		const std::string p = space == std::string::npos ? std::string() : platform_id(out.substr(0, space), out.substr(space + 1));
		if (p.empty()) return done(Result<std::string>::failure({ "UNSUPPORTED", "unknown platform: " + out }));
		done({ p, std::nullopt });
	});
}

uint32_t posix_cksum(std::string_view data) {
	uint32_t crc = 0;
	auto feed = [&crc](uint8_t byte) {
		crc ^= static_cast<uint32_t>(byte) << 24;
		for (int bit = 0; bit < 8; ++bit) crc = (crc & 0x80000000u) ? (crc << 1) ^ 0x04C11DB7u : crc << 1;
	};
	for (char c : data) feed(static_cast<uint8_t>(c));
	for (size_t n = data.size(); n; n >>= 8) feed(static_cast<uint8_t>(n & 0xFF));
	return ~crc;
}

void install_file(const std::shared_ptr<Host>& host, const fs::path& local, const std::string& remote_path, bool executable,
	std::function<void(Result<bool>)> done) {
	auto data = std::make_shared<std::string>();
	if (!files::read(local, *data)) return done(Result<bool>::failure({ "ENOENT", "cannot read " + files::generic(local) }));
	auto finish = [host, remote_path, executable](bool copied, std::function<void(Result<bool>)> done) {
		if (!executable) return done({ copied, std::nullopt });
		host->exec({ "chmod", "755", remote_path }, "~", {}, {}, [copied, done = std::move(done), remote_path](Result<ExecResult> c) {
			if (!c.ok()) return done(Result<bool>::failure(*c.error));
			if (c.value.code != 0) return done(Result<bool>::failure({ "EACCES", "chmod " + remote_path + ": " + c.value.err }));
			done({ copied, std::nullopt });
		});
	};
	auto copy = [host, data, remote_path, finish](std::function<void(Result<bool>)> done) {
		host->mkdir(parent_of(remote_path), true, [host, data, remote_path, finish, done = std::move(done)](Result<bool> made) mutable {
			if (!made.ok() && made.error->code != "EEXIST") return done(Result<bool>::failure(*made.error));
			host->write(remote_path, std::move(*data), std::nullopt, [finish, done = std::move(done)](Result<FileStat> w) mutable {
				if (!w.ok()) return done(Result<bool>::failure(*w.error));
				finish(true, std::move(done));
			});
		});
	};
	host->stat(remote_path, [host, data, remote_path, copy, finish, done = std::move(done)](Result<FileStat> st) mutable {
		if (!st.ok() || !st.value.exists || st.value.is_dir() || st.value.size != data->size()) return copy(std::move(done));
		// the same size: the same contents? (a rebuilt program, a one-letter edit)
		host->exec({ "cksum", remote_path }, "~", {}, {}, [data, copy, finish, done = std::move(done)](Result<ExecResult> r) mutable {
			const bool same = r.ok() && r.value.code == 0 && r.value.out.starts_with(std::to_string(posix_cksum(*data)) + " ");
			if (same) return finish(false, std::move(done));
			copy(std::move(done));
		});
	});
}

void ensure_plugin_host(const std::shared_ptr<Host>& host, std::function<void(Result<std::string>)> done) {
	const std::string server = host->server_executable();
	if (!host->remote() || server.empty()) return done(Result<std::string>::failure({ "UNSUPPORTED", "not a remote host" }));
	const std::string target = remote_plugin_host_path(server);
	detect_platform(host, [host, target, done = std::move(done)](Result<std::string> p) mutable {
		if (!p.ok()) return done(Result<std::string>::failure(*p.error));
		std::vector<std::string> looked;
		const fs::path local = locate_plugin_host_binary(p.value, looked);
		if (local.empty()) {
			std::string where;
			for (const std::string& l : looked) where += "\n  " + l;
			return done(Result<std::string>::failure(
				{ "ENOENT", std::format("No {} for {}. Expected one of:{}\nscripts/package_remote_server.sh builds it next to odin-server.", kPluginHostExe, p.value, where) }));
		}
		install_file(host, local, target, true, [target, done = std::move(done)](Result<bool> r) {
			if (!r.ok()) return done(Result<std::string>::failure(*r.error));
			done({ target, std::nullopt });
		});
	});
}

namespace {

struct StageItem {
	fs::path local;
	std::string relative;
	bool executable = false;
};
struct Stage {
	std::shared_ptr<Host> host;
	std::vector<StageItem> items;
	std::string dir;
	std::function<void(Result<std::string>)> done;
};

// one file after another (each a request on the connection)
void stage_step(const std::shared_ptr<Stage>& st, size_t i) {
	if (i >= st->items.size()) return st->done({ st->dir, std::nullopt });
	const StageItem& item = st->items[i];
	install_file(st->host, item.local, st->dir + "/" + item.relative, item.executable, [st, i](Result<bool> r) {
		if (!r.ok()) return st->done(Result<std::string>::failure(*r.error));
		stage_step(st, i + 1);
	});
}

} // namespace

void stage_plugin(const std::shared_ptr<Host>& host, const fs::path& local_dir, const std::string& id, const std::string& version,
	const plugins::NativeMap& native, std::function<void(Result<std::string>)> done) {
	const std::string server = host->server_executable();
	if (server.empty()) return done(Result<std::string>::failure({ "UNSUPPORTED", "not a remote host" }));
	auto st = std::make_shared<Stage>();
	st->host = host;
	st->dir = remote_plugin_dir(server, id, version);
	st->done = std::move(done);
	// every file; the programs of `native` executable
	std::set<std::string> programs;
	for (const auto& [platform, rel] : native) {
		std::string r = rel;
		std::replace(r.begin(), r.end(), '\\', '/');
		programs.insert(fs::path(r).lexically_normal().generic_string());
	}
	std::error_code ec;
	uintmax_t total = 0;
	for (auto it = fs::recursive_directory_iterator(local_dir, fs::directory_options::skip_permission_denied, ec); !ec && it != fs::recursive_directory_iterator();
		 it.increment(ec)) {
		if (!it->is_regular_file(ec)) continue;
		const std::string rel = fs::relative(it->path(), local_dir, ec).generic_string();
		if (rel.empty() || rel.starts_with("..")) continue;
		total += it->file_size(ec);
		st->items.push_back({ it->path(), rel, programs.count(rel) > 0 });
	}
	if (total > 64ull * 1024 * 1024) return st->done(Result<std::string>::failure({ "EFBIG", "the plugin is over 64 MiB" }));
	stage_step(st, 0);
}

void stage_native_plugin(const std::shared_ptr<Host>& host, const fs::path& local_dir, const std::string& id, const std::string& version,
	const plugins::NativeMap& native, std::function<void(Result<std::string>)> done) {
	detect_platform(host, [host, local_dir, id, version, native, done = std::move(done)](Result<std::string> p) mutable {
		if (!p.ok()) return done(Result<std::string>::failure(*p.error));
		const std::string platform = native_platform_of(p.value);
		// only the path: the build of that platform is in the package (it does not run here)
		const plugins::NativeResolution r = plugins::resolve_native(native, platform, local_dir, false);
		if (!r.ok()) return done(Result<std::string>::failure({ "UNSUPPORTED", r.error }));
		std::error_code ec;
		if (!fs::is_regular_file(r.exe, ec)) return done(Result<std::string>::failure({ "ENOENT", "the program of " + r.platform + " is missing: " + files::generic(r.exe) }));
		const std::string rel = fs::relative(r.exe, local_dir, ec).generic_string();
		stage_plugin(host, local_dir, id, version, native, [rel, done = std::move(done)](Result<std::string> d) {
			if (!d.ok()) return done(Result<std::string>::failure(*d.error));
			done({ d.value + "/" + rel, std::nullopt });
		});
	});
}

namespace {

class RemoteTransport : public plugins::PluginTransport {
public:
	explicit RemoteTransport(std::shared_ptr<ProcessHandle> handle) : handle_(std::move(handle)) {}
	bool write(std::string_view data) override { return handle_ && handle_->write(data); }
	void kill() override {
		if (handle_) handle_->kill();
	}

private:
	std::shared_ptr<ProcessHandle> handle_;
};

// the handle arrives after spawn() returns, its output maybe before: what was read is acknowledged
// once it is known
struct Ack {
	std::mutex mutex;
	std::weak_ptr<ProcessHandle> handle;
	size_t owed = 0;
	void consumed(size_t n) {
		std::shared_ptr<ProcessHandle> h;
		{
			std::lock_guard lock(mutex);
			h = handle.lock();
			if (!h) {
				owed += n;
				return;
			}
		}
		h->consumed(n);
	}
	void set(const std::shared_ptr<ProcessHandle>& h) {
		size_t n;
		{
			std::lock_guard lock(mutex);
			handle = h;
			n = std::exchange(owed, 0);
		}
		if (n && h) h->consumed(n);
	}
};

} // namespace

void start_plugin_host(const std::shared_ptr<Host>& host, plugins::TransportCallbacks callbacks,
	std::function<void(Result<std::shared_ptr<plugins::PluginTransport>>)> done) {
	using Started = Result<std::shared_ptr<plugins::PluginTransport>>;
	ensure_plugin_host(host, [host, callbacks = std::move(callbacks), done = std::move(done)](Result<std::string> path) mutable {
		if (!path.ok()) return done(Started::failure(*path.error));
		plugins::NativeSpec spec;
		spec.id = kPluginHostExe;
		spec.argv = { path.value };
		spec.dir = parent_of(path.value);
		std::string error;
		std::unique_ptr<plugins::PluginTransport> transport = remote_spawner(host)(spec, std::move(callbacks), error);
		if (!transport) return done(Started::failure({ "ENOENT", error }));
		done({ std::shared_ptr<plugins::PluginTransport>(std::move(transport)), std::nullopt });
	});
}

plugins::Spawner remote_spawner(std::shared_ptr<Host> host) {
	return [host](const plugins::NativeSpec& spec, plugins::TransportCallbacks cb, std::string& error) -> std::unique_ptr<plugins::PluginTransport> {
		if (!host || !host->connected()) {
			error = "the remote is not connected";
			return nullptr;
		}
		if (spec.argv.empty()) {
			error = "no program";
			return nullptr;
		}
		SpawnSpec s;
		s.argv = spec.argv;
		s.cwd = spec.cwd.empty() ? spec.dir : host_path(fs::path(spec.cwd));
		s.env = spec.env;
		s.env.push_back("ODIN_PLUGIN_ID=" + spec.id);
		s.env.push_back("ODIN_PLUGIN_DIR=" + spec.dir);
		s.stderr_apart = true;
		auto ack = std::make_shared<Ack>();
		auto exited = std::make_shared<std::atomic<bool>>(false);
		auto on_exit = cb.on_exit;
		SpawnCallbacks c;
		c.on_output = [ack, out = cb.on_stdout](std::string_view data) {
			if (out) out(data);
			ack->consumed(data.size());
		};
		c.on_stderr = [ack, err = cb.on_stderr](std::string_view data) {
			if (err) err(data);
			ack->consumed(data.size());
		};
		c.on_exit = [exited, on_exit](int code) {
			if (!exited->exchange(true) && on_exit) on_exit(code);
		};
		c.on_error = [exited, on_exit, err = cb.on_stderr](const Error& e) {
			if (err) err("remote: " + e.message + "\n");
			if (!exited->exchange(true) && on_exit) on_exit(-1);
		};
		std::shared_ptr<ProcessHandle> handle = host->spawn(std::move(s), std::move(c));
		if (!handle) {
			error = "cannot start " + spec.argv.front() + " on " + host->target().label();
			return nullptr;
		}
		ack->set(handle);
		return std::make_unique<RemoteTransport>(std::move(handle));
	};
}

} // namespace ed::remote
