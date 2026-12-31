// Native-executable plugins (src/plugins/native_plugin*, docs/plans/plugins.md P6): the manifest's
// `native` table resolved per platform, the `native` permission, the crash policy, the JSON-RPC
// peer, and the sample C plugin (sdk/samples/native-hello) for real: started, its commands
// registered and invoked, a workspace file read and written through the editor, crashes restarted
// then disabled, a hang stopped. Then the same plugin in a remote workspace over the local
// transport of the remote tests (`env HOME=<remote home> sh -c`, the slim server installed by the
// bootstrap): odin-plugin-host installed beside odin-server (the sample binary stands in for P3's
// host: it speaks the same protocol), the plugin staged there, run there, its workspace.read served
// from the remote's files through the Host.
#include "core/files.hpp"
#include "core/json.hpp"
#include "editor/language_files.hpp"
#include "plugins/native_plugin.hpp"
#include "plugins/remote_workspace.hpp"
#include "remote/connection.hpp"
#include "remote/host.hpp"
#include "remote/protocol.hpp"
#include "remote/remote_plugins.hpp"
#include "remote/routing.hpp"
#include "remote/target.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace ed {
void post_ui(std::function<void()> task) { task(); }
} // namespace ed

namespace {

namespace fs = std::filesystem;
using namespace ed;
using namespace ed::plugins;
using namespace std::chrono_literals;

int g_failures = 0;
int g_checks = 0;

#define CHECK(condition)                                                                       \
	do {                                                                                       \
		++g_checks;                                                                            \
		if (!(condition)) {                                                                    \
			++g_failures;                                                                      \
			std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #condition); \
		}                                                                                      \
	} while (0)

template <class Pred>
bool wait_until(Pred pred, std::chrono::milliseconds limit = 15000ms) {
	const auto end = std::chrono::steady_clock::now() + limit;
	while (std::chrono::steady_clock::now() < end) {
		if (pred()) return true;
		std::this_thread::sleep_for(10ms);
	}
	return pred();
}

Json sample_manifest() {
	std::string text, error;
	CHECK(files::read(fs::path(SAMPLES_DIR) / "native-hello" / "odin-plugin.toml", text));
	auto j = langfiles::parse_toml(text, &error);
	CHECK(j.has_value());
	return j ? *j : Json::object();
}

// the editor's side, small: the handlers of the editor are plugins/host_client's
struct RouterContext : WorkspaceScope {
	std::string plugin_id;
	std::function<void(const std::string& id, const std::string& title)> register_command;
	std::function<void(const std::string& text)> toast, log;
};
void route_request(const std::shared_ptr<const RouterContext>& ctx, const std::string& method, const Json& params, RpcPeer::Reply reply) {
	if (method == "log.write") {
		if (ctx->log) ctx->log(params["message"].as_string());
	} else if (method == "commands.register") {
		if (ctx->register_command) ctx->register_command(params["command"].as_string(), params["title"].as_string());
	} else if (method == "ui.toast") {
		if (ctx->toast) ctx->toast(params["text"].as_string());
	} else {
		if (!serve_workspace(ctx, method, params, reply)) reply(RpcResult::failure(kRpcMethodNotFound, method));
		return;
	}
	reply(RpcResult::success(Json(true)));
}

void test_platforms() {
	CHECK(native_platform("Darwin", "arm64") == "macos-arm64");
	CHECK(native_platform("darwin", "x86_64") == "macos-x86_64");
	CHECK(native_platform("Linux", "aarch64") == "linux-arm64");
	CHECK(native_platform("Linux", "amd64") == "linux-x86_64");
	CHECK(native_platform("Windows", "AMD64") == "windows-x86_64");
	CHECK(native_platform("Plan9", "x86_64").empty());
	CHECK(native_platform("Linux", "mips").empty());
	const std::string here = native_platform();
	CHECK(!here.empty());
	CHECK(platform_candidates("macos-arm64") == (std::vector<std::string>{ "macos-arm64", "macos-universal", "macos-x86_64" }));
	CHECK(platform_candidates("windows-arm64") == (std::vector<std::string>{ "windows-arm64", "windows-x86_64" }));
	CHECK(platform_candidates("linux-x86_64") == (std::vector<std::string>{ "linux-x86_64" }));
	CHECK(remote::server_platform_of("macos-arm64") == "darwin-arm64" && remote::native_platform_of("darwin-arm64") == "macos-arm64");
	CHECK(remote::server_platform_of("linux-x86_64") == "linux-x86_64");
}

void test_resolution(const fs::path& dir) {
	const Json manifest = sample_manifest();
	const NativeMap map = native_map(manifest);
	CHECK(map.size() == 5);
	const fs::path root = dir / "resolve";
	// paths only (a remote platform's build)
	NativeResolution r = resolve_native(map, "linux-x86_64", root, false);
	CHECK(r.ok() && r.platform == "linux-x86_64" && r.exe == (root / "bin" / "linux-x86_64" / "native-hello").lexically_normal());
	r = resolve_native(map, "windows-x86_64", root, false);
	CHECK(r.ok() && r.relative == "bin/windows-x86_64/native-hello.exe");
	// fallbacks: arm64 Windows runs the x64 build; arm64 macOS the x86_64 one when it has no own
	r = resolve_native(map, "windows-arm64", root, false);
	CHECK(r.ok() && r.platform == "windows-x86_64");
	NativeMap intel_only = { { "macos-x86_64", "bin/x" } };
	r = resolve_native(intel_only, "macos-arm64", root, false);
	CHECK(r.ok() && r.platform == "macos-x86_64");
	NativeMap universal = { { "macos-universal", "bin/u" }, { "macos-x86_64", "bin/x" } };
	CHECK(resolve_native(universal, "macos-arm64", root, false).platform == "macos-universal");
	// no build for it
	r = resolve_native(intel_only, "linux-arm64", root, false);
	CHECK(!r.ok() && r.error.find("no build for linux-arm64") != std::string::npos && r.error.find("macos-x86_64") != std::string::npos);
	CHECK(!resolve_native({}, "linux-arm64", root, false).ok());
	// never outside the package
	CHECK(!resolve_native({ { "linux-x86_64", "../../bin/sh" } }, "linux-x86_64", root, false).ok());
	CHECK(!resolve_native({ { "linux-x86_64", "/bin/sh" } }, "linux-x86_64", root, false).ok());
	CHECK(!resolve_native({ { "linux-x86_64", "bin/../../x" } }, "linux-x86_64", root, false).ok());
	CHECK(resolve_native({ { "linux-x86_64", "bin/./a/../tool" } }, "linux-x86_64", root, false).ok());
	CHECK(!resolve_native({ { "windows-x86_64", "C:\\Windows\\cmd.exe" } }, "windows-x86_64", root, false).ok());
	// the file must be there for this machine
	r = resolve_native(map, native_platform(), root, true);
	CHECK(!r.ok() && r.error.find("missing") != std::string::npos);
	fs::create_directories(root / "bin" / native_platform());
	CHECK(files::write(root / "bin" / native_platform() / "native-hello", "x"));
	CHECK(files::write(root / "bin" / native_platform() / "native-hello.exe", "x"));
	r = resolve_native(map, native_platform(), root, true);
	CHECK(r.ok());
	// keys compared without case
	CHECK(resolve_native({ { "Linux-X86_64", "bin/t" } }, "linux-x86_64", root, false).ok());
	// a manifest without native
	CHECK(native_map(Json::object({ { "id", "x" } })).empty());

	// the permission
	std::string why;
	CHECK(native_allowed({ "native", "fs:workspace" }, { "native" }, why));
	CHECK(!native_allowed({ "fs:workspace" }, { "native" }, why) && why.find("declare") != std::string::npos);
	CHECK(!native_allowed({ "native" }, { "fs:workspace" }, why) && why.find("not allowed") != std::string::npos);
	const std::string text = native_approval_text("Native Hello", "odin", "macos-arm64", "bin/macos-arm64/native-hello");
	CHECK(text.find("Native Hello") != std::string::npos && text.find("odin") != std::string::npos && text.find("not sandboxed") != std::string::npos);
	CHECK(std::string(kNativeBadge) == "Runs native code");
}

void test_policy() {
	RestartPolicy p;
	const auto t0 = RestartPolicy::Clock::now();
	CHECK(p.on_crash(t0));
	CHECK(p.on_crash(t0 + 10s));
	CHECK(p.on_crash(t0 + 20s));
	CHECK(!p.on_crash(t0 + 30s)); // the 4th within 5 minutes
	// later: the old ones have left the window
	RestartPolicy q;
	CHECK(q.on_crash(t0) && q.on_crash(t0 + 1s) && q.on_crash(t0 + 2s));
	CHECK(q.on_crash(t0 + 302s));
	CHECK(RestartPolicy::backoff(1) == 200ms && RestartPolicy::backoff(2) == 400ms && RestartPolicy::backoff(30) == 6400ms);
}

void test_rpc() {
	std::shared_ptr<RpcPeer> a, b;
	std::vector<std::string> sent;
	a = std::make_shared<RpcPeer>([&](std::string_view line) {
		sent.emplace_back(line);
		b->feed(std::string(line) + "\n");
		return true;
	});
	b = std::make_shared<RpcPeer>([&](std::string_view line) {
		a->feed(std::string(line) + "\r\n"); // CR LF tolerated
		return true;
	});
	std::vector<std::string> notes;
	b->set_request_handler([](const std::string& method, const Json& params, RpcPeer::Reply reply) {
		if (method == "echo") reply(RpcResult::success(params));
		else if (method == "twice") {
			reply(RpcResult::success(1));
			reply(RpcResult::success(2)); // ignored
		} else reply(RpcResult::failure(kRpcMethodNotFound, "no " + method));
	});
	b->set_notification_handler([&](const std::string& method, const Json& params) { notes.push_back(method + ":" + params["k"].as_string()); });
	Json got;
	a->request("echo", Json::object({ { "x", 7 } }), [&](RpcResult r) { got = r.ok() ? r.result : Json(); });
	CHECK(got["x"].as_int() == 7);
	CHECK(!sent.empty() && sent[0].find("\"jsonrpc\":\"2.0\"") != std::string::npos && sent[0].find("\"method\":\"echo\"") != std::string::npos);
	std::optional<RpcError> err;
	a->request("nope", Json::object(), [&](RpcResult r) { err = r.error; });
	CHECK(err && err->code == kRpcMethodNotFound && err->message == "no nope");
	int answers = 0;
	a->request("twice", Json::object(), [&](RpcResult) { ++answers; });
	CHECK(answers == 1);
	a->notify("event", Json::object({ { "k", "v" } }));
	CHECK(notes.size() == 1 && notes[0] == "event:v");
	CHECK(a->pending() == 0);

	// chunks split anywhere; a bad line counted and skipped; core/ipc's string errors understood
	RpcPeer c([](std::string_view) { return true; });
	std::string message;
	c.request("m", Json::object(), [&](RpcResult r) { message = r.ok() ? "ok" : r.error->message; });
	c.feed("garbage\n{\"jsonrpc\":\"2.0\",\"id\":1,\"err");
	CHECK(message.empty());
	c.feed("or\":\"why\"}\n");
	CHECK(message == "why");
	CHECK(c.bad_lines() == 1);
	// an answer to nobody: ignored
	c.feed("{\"jsonrpc\":\"2.0\",\"id\":99,\"result\":1}\n");

	// deadlines and the end of the process
	RpcPeer d([](std::string_view) { return true; });
	int timed_out = 0, gone = 0;
	d.request("slow", Json::object(), [&](RpcResult r) { timed_out += r.error && r.error->code == kRpcTimeout; }, 50ms);
	d.request("forever", Json::object(), [&](RpcResult r) { gone += r.error && r.error->code == kRpcGone; });
	CHECK(d.expire(RpcPeer::Clock::now()) == 0);
	CHECK(d.expire(RpcPeer::Clock::now() + 100ms) == 1 && timed_out == 1);
	// not while it waits for the editor: a dialog it opened takes as long as the user
	RpcPeer::Reply dialog;
	int late = 0;
	d.set_request_handler([&](const std::string&, const Json&, RpcPeer::Reply reply) { dialog = std::move(reply); });
	d.request("asks", Json::object(), [&](RpcResult r) { late += r.error && r.error->code == kRpcTimeout; }, 50ms);
	d.feed("{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"ui.input\",\"params\":{}}\n");
	CHECK(d.expire(RpcPeer::Clock::now() + 10min) == 0 && dialog);
	dialog(RpcResult::success("typed"));
	CHECK(d.expire(RpcPeer::Clock::now() + 20min) == 1 && late == 1);
	d.fail_all(kRpcGone, "ended");
	CHECK(gone == 1 && d.pending() == 0);
	// a send that fails: the request fails at once
	RpcPeer e([](std::string_view) { return false; });
	bool failed = false;
	e.request("x", Json::object(), [&](RpcResult r) { failed = !r.ok(); });
	CHECK(failed && e.pending() == 0);
}

void test_paths() {
	RouterContext local;
	local.roots = { fs::path("/w/acme"), fs::path("/w/lib") };
	ResolvedPath p = resolve_plugin_path(local, "README.md");
	CHECK(p.error.empty() && p.inside && files::generic(p.editor) == "/w/acme/README.md");
	p = resolve_plugin_path(local, "src/./a/../b.c");
	CHECK(p.inside && files::generic(p.editor) == "/w/acme/src/b.c");
	CHECK(!resolve_plugin_path(local, "../secret").error.empty());
	p = resolve_plugin_path(local, "/w/lib/x.h");
	CHECK(p.inside);
	p = resolve_plugin_path(local, "/w/acme/../other/x");
	CHECK(p.error.empty() && !p.inside);
	p = resolve_plugin_path(local, "/w/acmeX/y");
	CHECK(!p.inside);
	CHECK(!resolve_plugin_path(local, "").error.empty());

	RouterContext remote;
	remote.remote = true;
	remote.roots = { fs::path("ssh://acme-dev/home/alice/acme") };
	p = resolve_plugin_path(remote, "README.md");
	CHECK(p.inside && files::generic(p.editor) == "ssh://acme-dev/home/alice/acme/README.md");
	p = resolve_plugin_path(remote, "/home/alice/acme/src/main.c"); // a host path: the remote's
	CHECK(p.inside && files::generic(p.editor) == "ssh://acme-dev/home/alice/acme/src/main.c");
	p = resolve_plugin_path(remote, "/etc/passwd");
	CHECK(!p.inside && files::generic(p.editor) == "ssh://acme-dev/etc/passwd");
	p = resolve_plugin_path(remote, "ssh://acme-dev/home/alice/acme/../bob/x");
	CHECK(!p.inside);

	// permissions: fs:workspace inside only, fs:any anywhere
	auto ctx = std::make_shared<RouterContext>(local);
	ctx->plugin_id = "acme.x";
	std::optional<RpcResult> out;
	route_request(ctx, "workspace.read", Json::object({ { "path", "README.md" } }), [&](RpcResult r) { out = r; });
	CHECK(out && !out->ok() && out->error->code == kRpcDenied && out->error->message.find("fs:workspace") != std::string::npos);
	ctx->granted = { "fs:workspace" };
	out.reset();
	route_request(ctx, "workspace.read", Json::object({ { "path", "/etc/hosts" } }), [&](RpcResult r) { out = r; });
	CHECK(out && !out->ok() && out->error->code == kRpcDenied && out->error->message.find("fs:any") != std::string::npos);
	// its own folder: read, never written
	local.plugin_dir = "/cfg/plugins/acme.x";
	remote.plugin_dir = "/home/alice/.odin-server/1/plugins/acme.x/1.0.0";
	CHECK(resolve_plugin_path(local, "/cfg/plugins/acme.x/a.lua").own && !resolve_plugin_path(local, "/cfg/plugins/acme.x2/a.lua").own);
	CHECK(resolve_plugin_path(remote, "/home/alice/.odin-server/1/plugins/acme.x/1.0.0/a.lua").own && !resolve_plugin_path(remote, "/home/alice/x").own);
	CHECK(remote::posix_cksum("") == 4294967295u && remote::posix_cksum("123456789") == 930766865u);
	out.reset();
	route_request(ctx, "nothing.here", Json::object(), [&](RpcResult r) { out = r; });
	CHECK(out && !out->ok() && out->error->code == kRpcMethodNotFound);
	out.reset();
	route_request(ctx, "workspace.folders", Json::object(), [&](RpcResult r) { out = r; });
	CHECK(out && out->ok() && out->result.size() == 2 && out->result[0].as_string() == "/w/acme");
	auto rctx = std::make_shared<RouterContext>(remote);
	out.reset();
	route_request(rctx, "workspace.folders", Json::object(), [&](RpcResult r) { out = r; });
	CHECK(out && out->ok() && out->result[0].as_string() == "/home/alice/acme"); // the host's paths
}

// what a plugin did, seen from the editor
struct Observed {
	std::mutex mutex;
	std::vector<std::string> commands, toasts, logs, states, notices;
	size_t count(const std::string& id) {
		std::lock_guard lock(mutex);
		return static_cast<size_t>(std::count(commands.begin(), commands.end(), id));
	}
	size_t size() {
		std::lock_guard lock(mutex);
		return commands.size();
	}
	bool has_state(const std::string& s) {
		std::lock_guard lock(mutex);
		return std::find(states.begin(), states.end(), s) != states.end();
	}
};

std::shared_ptr<RouterContext> router_for(const std::shared_ptr<Observed>& seen, std::vector<fs::path> roots, bool remote_paths) {
	auto ctx = std::make_shared<RouterContext>();
	ctx->plugin_id = "odin.native-hello";
	ctx->granted = { "native", "fs:workspace" };
	ctx->roots = std::move(roots);
	ctx->remote = remote_paths;
	ctx->register_command = [seen](const std::string& id, const std::string&) {
		std::lock_guard lock(seen->mutex);
		seen->commands.push_back(id);
	};
	ctx->toast = [seen](const std::string& t) {
		std::lock_guard lock(seen->mutex);
		seen->toasts.push_back(t);
	};
	ctx->log = [seen](const std::string& m) {
		std::lock_guard lock(seen->mutex);
		seen->logs.push_back(m);
	};
	return ctx;
}

NativePlugin::Callbacks callbacks_for(const std::shared_ptr<Observed>& seen, const std::shared_ptr<RouterContext>& ctx) {
	NativePlugin::Callbacks cb;
	cb.on_request = [ctx](const std::string& method, const Json& params, RpcPeer::Reply reply) { route_request(ctx, method, params, std::move(reply)); };
	cb.on_state = [seen](NativeState s, const std::string& message) {
		std::lock_guard lock(seen->mutex);
		seen->states.push_back(to_string(s));
		if (!message.empty()) seen->notices.push_back(message);
	};
	return cb;
}

// a request of a plugin to the editor, waited for
RpcResult ask(const std::shared_ptr<RouterContext>& ctx, const std::string& method, Json params) {
	auto m = std::make_shared<std::mutex>();
	auto out = std::make_shared<std::optional<RpcResult>>();
	route_request(ctx, method, params, [m, out](RpcResult r) {
		std::lock_guard lock(*m);
		*out = std::move(r);
	});
	wait_until([&] {
		std::lock_guard lock(*m);
		return out->has_value();
	});
	std::lock_guard lock(*m);
	return *out ? **out : RpcResult::failure(-1, "no answer");
}

// find and search over a folder that has README.md and src/deep/a.txt ("needle here" on line 2)
void check_walk(const std::shared_ptr<RouterContext>& ctx) {
	CHECK(ask(ctx, "workspace.write", Json::object({ { "path", "src/deep/a.txt" }, { "text", "one\nneedle here\n" } })).ok()); // folders made
	RpcResult r = ask(ctx, "workspace.read", Json::object({ { "path", "src/deep/a.txt" } }));
	CHECK(r.ok() && r.result.is_string() && r.result.as_string() == "one\nneedle here\n");
	r = ask(ctx, "workspace.find", Json::object({ { "glob", "*.txt" } }));
	CHECK(r.ok() && r.result.size() >= 1);
	bool found = false;
	for (const Json& f : r.result.items()) {
		found = found || f.as_string() == "src/deep/a.txt";
		CHECK(f.as_string().ends_with(".txt"));
	}
	CHECK(found);
	r = ask(ctx, "workspace.search", Json::object({ { "query", "needle" } }));
	CHECK(r.ok() && r.result.size() == 1 && r.result[0]["path"].as_string() == "src/deep/a.txt" && r.result[0]["line"].as_int() == 2 &&
		r.result[0]["column"].as_int() == 1 && r.result[0]["text"].as_string() == "needle here");
	CHECK(!ask(ctx, "workspace.search", Json::object()).ok());
	auto denied = std::make_shared<RouterContext>(*ctx);
	denied->granted = { "native" };
	CHECK(ask(denied, "workspace.find", Json::object()).error.has_value());
}

RpcResult call(const std::shared_ptr<NativePlugin>& p, const std::string& command, std::chrono::milliseconds limit = 15000ms) {
	std::mutex m;
	std::optional<RpcResult> out;
	p->invoke_command(command, Json::object(), [&](RpcResult r) {
		std::lock_guard lock(m);
		out = std::move(r);
	});
	wait_until([&] {
		std::lock_guard lock(m);
		return out.has_value();
	}, limit);
	std::lock_guard lock(m);
	return out ? *out : RpcResult::failure(-1, "no answer");
}

// a plugin folder with the sample's manifest and the built program for this platform
fs::path make_plugin(const fs::path& dir) {
	const fs::path plugin = dir / "plugins" / "odin.native-hello";
	const fs::path exe = plugin / "bin" / native_platform() / (native_platform().starts_with("windows") ? "native-hello.exe" : "native-hello");
	fs::create_directories(exe.parent_path());
	std::string manifest, program;
	CHECK(files::read(fs::path(SAMPLES_DIR) / "native-hello" / "odin-plugin.toml", manifest));
	CHECK(files::write(plugin / "odin-plugin.toml", manifest));
	CHECK(files::read(fs::path(NATIVE_HELLO_BIN), program));
	CHECK(files::write(exe, program));
	fs::permissions(exe, fs::perms::owner_all, fs::perm_options::replace);
	return plugin;
}

void test_local(const fs::path& dir) {
	const fs::path plugin = make_plugin(dir);
	const fs::path workspace = dir / "workspace";
	fs::create_directories(workspace);
	const std::string readme = "# acme\nlocal readme\n";
	CHECK(files::write(workspace / "README.md", readme));

	std::string text, error;
	CHECK(files::read(plugin / "odin-plugin.toml", text));
	auto manifest = langfiles::parse_toml(text, &error);
	CHECK(manifest.has_value());
	if (!manifest) return;
	const NativeResolution r = resolve_native(native_map(*manifest), native_platform(), plugin);
	CHECK(r.ok());
	if (!r.ok()) {
		std::fprintf(stderr, "resolve: %s\n", r.error.c_str());
		return;
	}
	std::vector<std::string> declared;
	for (const Json& p : (*manifest)["permissions"].items()) declared.push_back(p.as_string());
	std::string why;
	CHECK(native_allowed(declared, { "native", "fs:workspace" }, why));

	auto seen = std::make_shared<Observed>();
	auto ctx = router_for(seen, { workspace }, false);
	NativeSpec spec;
	spec.id = "odin.native-hello";
	spec.name = "Native Hello";
	spec.argv = { files::generic(r.exe) };
	spec.dir = files::generic(plugin);
	spec.cwd = files::generic(workspace);
	spec.granted = ctx->granted;
	NativePlugin::Options options;
	options.request_timeout = 1500ms;
	auto p = NativePlugin::create(spec, callbacks_for(seen, ctx), local_spawner(), options);
	CHECK(p->start(error));
	CHECK(wait_until([&] { return p->state() == NativeState::Running; }));
	CHECK(wait_until([&] { return seen->size() >= 5; }));
	CHECK(seen->count("odin.native-hello.greet") == 1 && seen->count("odin.native-hello.hang") == 1);
	const long long first_pid = p->pid();
	CHECK(first_pid > 0);

	RpcResult g = call(p, "odin.native-hello.greet");
	CHECK(g.ok() && g.result["message"].as_string().find("Hello from native code (C, " + native_platform()) != std::string::npos);
	CHECK(wait_until([&] {
		std::lock_guard lock(seen->mutex);
		return !seen->toasts.empty() && !seen->logs.empty();
	}));
	RpcResult c = call(p, "odin.native-hello.count");
	CHECK(c.ok() && c.result["bytes"].as_int() == static_cast<int>(readme.size()));
	RpcResult w = call(p, "odin.native-hello.write");
	CHECK(w.ok());
	std::string written;
	CHECK(files::read(workspace / "native-hello.txt", written) && written == "written by native code\n");
	check_walk(ctx);
	p->send_event("file_saved", Json::object({ { "path", "README.md" } }));
	CHECK(call(p, "odin.native-hello.nope").error.has_value());

	// a crash: restarted, loaded again, its commands registered again
	RpcResult crashed = call(p, "odin.native-hello.crash");
	CHECK(!crashed.ok() && crashed.error->code == kRpcGone);
	CHECK(wait_until([&] { return seen->count("odin.native-hello.greet") == 2 && p->state() == NativeState::Running; }));
	CHECK(p->restarts() == 1 && p->pid() != first_pid);
	CHECK(call(p, "odin.native-hello.greet").ok());
	// a hang: the time budget stops it (a crash for the policy)
	RpcResult hung = call(p, "odin.native-hello.hang", 10000ms);
	CHECK(!hung.ok() && hung.error->code == kRpcTimeout);
	CHECK(wait_until([&] { return seen->count("odin.native-hello.greet") == 3 && p->state() == NativeState::Running; }));
	// two more crashes in the window: the fourth disables it, with a notice
	call(p, "odin.native-hello.crash");
	CHECK(wait_until([&] { return seen->count("odin.native-hello.greet") == 4 && p->state() == NativeState::Running; }));
	call(p, "odin.native-hello.crash");
	CHECK(wait_until([&] { return p->state() == NativeState::Disabled; }));
	CHECK(p->restarts() == 3);
	{
		std::lock_guard lock(seen->mutex);
		CHECK(!seen->notices.empty() && seen->notices.back().find("was disabled") != std::string::npos);
	}
	CHECK(!call(p, "odin.native-hello.greet").ok());
	// enabled again by the user
	p->reset_policy();
	CHECK(p->start(error));
	CHECK(wait_until([&] { return p->state() == NativeState::Running; }));
	CHECK(call(p, "odin.native-hello.greet").ok());
	// stopped: unloaded, no restart
	p->stop();
	CHECK(p->state() == NativeState::Stopped);
	std::this_thread::sleep_for(300ms);
	CHECK(p->state() == NativeState::Stopped);
	p.reset();

	// without fs:workspace the editor refuses its read
	auto seen2 = std::make_shared<Observed>();
	auto ctx2 = router_for(seen2, { workspace }, false);
	ctx2->granted = { "native" };
	auto q = NativePlugin::create(spec, callbacks_for(seen2, ctx2));
	CHECK(q->start(error));
	CHECK(wait_until([&] { return q->state() == NativeState::Running; }));
	RpcResult denied = call(q, "odin.native-hello.count");
	CHECK(!denied.ok() && denied.error->message.find("fs:workspace") != std::string::npos);
	q.reset(); // destroyed while running: the process ends

	// a program that cannot start
	NativeSpec missing = spec;
	missing.argv = { files::generic(dir / "nope" / "native-hello") };
	auto m = NativePlugin::create(missing, {});
	CHECK(!m->start(error) || wait_until([&] { return m->state() != NativeState::Starting; }));
}

#ifndef _WIN32
void test_remote(const fs::path& dir) {
	using namespace ed::remote;
	const fs::path remote_home = dir / "remote-home", project = remote_home / "acme";
	fs::create_directories(project);
	const std::string readme = "# acme on the remote\nthis text is longer than the local one\n";
	CHECK(files::write(project / "README.md", readme));
	const fs::path plugin = make_plugin(dir / "local");

	// the package's remote binaries: the sample stands in for odin-plugin-host (same protocol)
	const fs::path binaries = dir / "binaries";
	fs::create_directories(binaries / local_platform_id());
	std::string program;
	CHECK(files::read(fs::path(NATIVE_HELLO_BIN), program));
	CHECK(files::write(binaries / local_platform_id() / kPluginHostExe, program));
	setenv("ODIN_REMOTE_BINARIES", files::generic(binaries).c_str(), 1);
	std::vector<std::string> looked;
	CHECK(locate_plugin_host_binary(local_platform_id(), looked) == binaries / local_platform_id() / kPluginHostExe);
	CHECK(locate_plugin_host_binary("linux-mips", looked).empty() && !looked.empty());

	ConnectOptions o;
	o.transport = { "env", "HOME=" + files::generic(remote_home), "sh", "-c" };
	o.find_binary = [](const std::string& platform, std::vector<std::string>& l) {
		l.push_back(REMOTE_SERVER_BINARY);
		return platform == local_platform_id() ? fs::path(REMOTE_SERVER_BINARY) : fs::path();
	};
	auto connection = Connection::create(*Target::parse("acme-dev"), o);
	connection->connect();
	CHECK(wait_until([&] { return connection->connected() || connection->state() == Connection::State::Error; }, 30000ms));
	if (!connection->connected()) {
		std::fprintf(stderr, "connection failed: %s\n", connection->detail().c_str());
		CHECK(false);
		return;
	}
	auto host = make_remote_host(connection);
	register_host(host);
	const std::string server = host->server_executable();
	CHECK(server.find(".odin-server/") != std::string::npos);

	auto sync = [](auto start) {
		std::mutex m;
		std::optional<Result<std::string>> out;
		start([&](Result<std::string> r) {
			std::lock_guard lock(m);
			out = std::move(r);
		});
		wait_until([&] {
			std::lock_guard lock(m);
			return out.has_value();
		}, 30000ms);
		std::lock_guard lock(m);
		return out ? *out : Result<std::string>::failure({ "TIMEOUT", "no answer" });
	};

	// the platform, then odin-plugin-host beside odin-server
	Result<std::string> platform = sync([&](auto done) { detect_platform(host, done); });
	CHECK(platform.ok() && platform.value == local_platform_id());
	Result<std::string> installed = sync([&](auto done) { ensure_plugin_host(host, done); });
	CHECK(installed.ok());
	if (installed.ok()) {
		CHECK(installed.value == remote_plugin_host_path(server));
		CHECK(fs::path(installed.value).parent_path() == fs::path(server).parent_path());
		std::error_code ec;
		CHECK(fs::is_regular_file(installed.value, ec) && (fs::status(installed.value, ec).permissions() & fs::perms::owner_exec) != fs::perms::none);
	}
	CHECK(sync([&](auto done) { ensure_plugin_host(host, done); }).ok()); // there already: not copied again
	// a file of the same size with other contents is sent again
	const std::string same_size = files::generic(dir / "same.txt"), there = files::generic(remote_home / "same.txt");
	CHECK(files::write(same_size, "aaaa") && files::write(there, "bbbb"));
	auto install = [&] {
		return sync([&](auto done) {
			install_file(host, same_size, there, false, [done](Result<bool> r) { r.ok() ? done({ r.value ? "copied" : "kept", std::nullopt }) : done(Result<std::string>::failure(*r.error)); });
		});
	};
	CHECK(install().value == "copied");
	std::string now;
	CHECK(files::read(there, now) && now == "aaaa");
	CHECK(install().value == "kept");

	// the plugin host itself started on the remote (stdio over the connection): plugin.load answered
	{
		std::shared_ptr<PluginTransport> transport;
		auto peer = std::make_shared<RpcPeer>([&](std::string_view line) { return transport && transport->write(std::string(line) + "\n"); });
		auto exits = std::make_shared<std::atomic<int>>(0);
		TransportCallbacks tcb;
		tcb.on_stdout = [peer](std::string_view chunk) { peer->feed(chunk); };
		tcb.on_exit = [exits](int) { ++*exits; };
		Result<std::string> started = sync([&](auto done) {
			start_plugin_host(host, tcb, [&transport, done](Result<std::shared_ptr<PluginTransport>> r) {
				transport = r.value;
				r.ok() ? done({ "started", std::nullopt }) : done(Result<std::string>::failure(*r.error));
			});
		});
		CHECK(started.ok() && transport);
		std::atomic<bool> loaded{ false };
		peer->request("plugin.load", Json::object({ { "id", "acme.x" }, { "dir", "/" }, { "main", "" } }), [&](RpcResult r) { loaded = r.ok(); });
		CHECK(wait_until([&] { return loaded.load(); }));
		if (transport) transport->kill();
		CHECK(wait_until([&] { return exits->load() == 1; }));
	}
	// the local Host has no odin-server beside which to install it
	CHECK(!sync([&](auto done) { ensure_plugin_host(local_host(), done); }).ok());

	// the native plugin: staged for the remote's platform, then run there
	std::string text, error;
	CHECK(files::read(plugin / "odin-plugin.toml", text));
	const NativeMap map = native_map(*langfiles::parse_toml(text, &error));
	Result<std::string> staged = sync([&](auto done) { stage_native_plugin(host, plugin, "odin.native-hello", "1.0.0", map, done); });
	CHECK(staged.ok());
	if (!staged.ok()) {
		std::fprintf(stderr, "stage: %s\n", staged.error->message.c_str());
		unregister_host("ssh://acme-dev");
		connection->disconnect();
		return;
	}
	const std::string remote_dir = remote_plugin_dir(server, "odin.native-hello", "1.0.0");
	CHECK(staged.value == remote_dir + "/bin/" + native_platform() + "/native-hello");
	std::error_code ec;
	CHECK(fs::is_regular_file(remote_dir + "/odin-plugin.toml", ec));
	// a package with no build for the remote's platform: not staged
	NativeMap none = { { "windows-x86_64", "bin/windows-x86_64/native-hello.exe" } };
	Result<std::string> refused = sync([&](auto done) { stage_native_plugin(host, plugin, "odin.native-hello", "1.0.0", none, done); });
	CHECK(!refused.ok() && refused.error->message.find("no build for") != std::string::npos);

	const std::string uri = "ssh://acme-dev" + files::generic(project);
	auto seen = std::make_shared<Observed>();
	auto ctx = router_for(seen, { fs::path(uri) }, true);
	NativeSpec spec;
	spec.id = "odin.native-hello";
	spec.name = "Native Hello";
	spec.argv = { staged.value };
	spec.dir = remote_dir;
	spec.cwd = uri;
	spec.granted = ctx->granted;
	auto p = NativePlugin::create(spec, callbacks_for(seen, ctx), remote_spawner(host));
	CHECK(p->start(error));
	CHECK(wait_until([&] { return p->state() == NativeState::Running; }, 20000ms));
	CHECK(wait_until([&] { return seen->size() >= 5; }, 20000ms));
	RpcResult g = call(p, "odin.native-hello.greet");
	CHECK(g.ok() && g.result["message"].as_string().find("Hello from native code") != std::string::npos);
	// its workspace.read: the remote's README (through the Host), not a local file
	RpcResult c = call(p, "odin.native-hello.count");
	CHECK(c.ok() && c.result["bytes"].as_int() == static_cast<int>(readme.size()));
	RpcResult w = call(p, "odin.native-hello.write");
	CHECK(w.ok());
	std::string written;
	CHECK(files::read(project / "native-hello.txt", written) && written == "written by native code\n");
	check_walk(ctx);
	// a link out of the workspace is followed before the path is judged; fs:any goes anywhere
	CHECK(files::write(remote_home / "secret.txt", "secret"));
	fs::create_symlink(remote_home, project / "out", ec);
	fs::create_symlink(remote_home / "secret.txt", project / "link.txt", ec);
	for (const char* path : { "out/secret.txt", "link.txt" }) {
		RpcResult r = ask(ctx, "workspace.read", Json::object({ { "path", path } }));
		CHECK(!r.ok() && r.error->code == kRpcDenied);
	}
	const RpcResult found = ask(ctx, "workspace.find", Json::object()); // (kept: a loop over a temporary's member reads freed memory)
	for (const Json& f : found.result.items()) CHECK(!f.as_string().starts_with("out") && f.as_string() != "link.txt");
	CHECK(ask(ctx, "workspace.search", Json::object({ { "query", "secret" } })).result.size() == 0);
	CHECK(ask(ctx, "workspace.write", Json::object({ { "path", "out/new/x.txt" }, { "text", "x" } })).error.has_value() && !fs::exists(remote_home / "new"));
	auto anywhere = std::make_shared<RouterContext>(*ctx);
	anywhere->granted = { "fs:any" };
	CHECK(ask(anywhere, "workspace.read", Json::object({ { "path", "out/secret.txt" } })).ok());
	auto own = std::make_shared<RouterContext>(*ctx);
	own->granted = {};
	own->plugin_dir = remote_dir;
	CHECK(ask(own, "workspace.read", Json::object({ { "path", remote_dir + "/odin-plugin.toml" } })).ok());
	CHECK(!ask(own, "workspace.write", Json::object({ { "path", remote_dir + "/x" }, { "text", "x" } })).ok());
	fs::remove(project / "out", ec);
	fs::remove(project / "link.txt", ec);
	// commands sent together, each waiting for the editor: all answered
	auto answered = std::make_shared<std::atomic<int>>(0);
	for (const char* command : { "odin.native-hello.count", "odin.native-hello.write", "odin.native-hello.count" })
		p->invoke_command(command, Json::object(), [answered](RpcResult r) { *answered += r.ok(); });
	CHECK(wait_until([&] { return answered->load() == 3; }));
	// a crash on the remote: restarted there
	call(p, "odin.native-hello.crash");
	CHECK(wait_until([&] { return seen->count("odin.native-hello.greet") == 2 && p->state() == NativeState::Running; }, 20000ms));
	CHECK(call(p, "odin.native-hello.greet").ok());
	p->stop();
	CHECK(p->state() == NativeState::Stopped);
	p.reset();

	unregister_host("ssh://acme-dev");
	host.reset();
	connection->disconnect();
	unsetenv("ODIN_REMOTE_BINARIES");
}
#endif

} // namespace

int main() {
	std::error_code error;
	fs::path dir = fs::temp_directory_path() / ("odin_native_plugin_" + std::to_string(std::random_device{}()));
	fs::create_directories(dir, error);
	dir = fs::canonical(dir, error);
	test_platforms();
	test_resolution(dir);
	test_policy();
	test_rpc();
	test_paths();
	test_local(dir);
#ifndef _WIN32
	test_remote(dir);
#endif
	fs::remove_all(dir, error);
	std::printf("%d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
