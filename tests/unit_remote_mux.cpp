// Remote development, phase 4 (docs/remote.md): the persistent server and what runs on the host
// without the editor. Over the local "transport" (`env HOME=<remote-home> sh -c`, the slim server
// installed by the bootstrap): a terminal kept across a dropped transport and attached again with
// only what it printed meanwhile, the same terminal taken by another client (a restarted editor)
// with its scrollback replayed, proc/sessions, a closed terminal not kept, the persistent server
// stopped; ping and the latency meter; a server of another version kept (stale) instead of a
// silent reinstall; the routines service of the host driven over the connection (daemon/*), its
// inbox items drained back. No network, no real host, nothing outside a temporary folder.
#include "core/files.hpp"
#include "core/json.hpp"
#include "core/process.hpp"
#include "remote/connection.hpp"
#include "remote/host.hpp"
#include "remote/latency.hpp"
#include "remote/protocol.hpp"
#include "remote/remote_pty.hpp"
#include "remote/target.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace fs = std::filesystem;
using namespace ed;
using namespace ed::remote;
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
		std::this_thread::sleep_for(20ms);
	}
	return pred();
}

size_t count_of(const std::string& text, const std::string& what) {
	size_t n = 0;
	for (size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + what.size())) ++n;
	return n;
}

ConnectOptions local_transport(const fs::path& remote_home, int keep_minutes, std::atomic<int>* installs = nullptr) {
	ConnectOptions o;
	o.transport = { "env", "HOME=" + files::generic(remote_home), "CUSTOM_EDITOR_MUX_IDLE_MS=1500", "XDG_CONFIG_HOME=" + files::generic(remote_home / ".config"),
		"CUSTOM_EDITOR_NO_NOTIFY=1", "sh", "-c" };
	const std::string binary = REMOTE_SERVER_BINARY;
	o.find_binary = [binary, installs](const std::string& platform, std::vector<std::string>& looked) {
		looked.push_back(binary);
		if (installs) ++*installs;
		return platform == local_platform_id() ? fs::path(binary) : fs::path();
	};
	o.keep_minutes = keep_minutes;
	o.first_backoff = 200ms;
	o.connect_timeout = 20000ms;
	return o;
}

// a terminal's output as it arrives
struct Screen {
	std::mutex mutex;
	std::string text;
	std::atomic<bool> ended{ false };
	std::string error;
	SpawnCallbacks callbacks(std::shared_ptr<ProcessHandle>* handle = nullptr) {
		SpawnCallbacks cb;
		cb.on_output = [this, handle](std::string_view data) {
			{
				std::lock_guard lock(mutex);
				text.append(data);
			}
			if (handle && *handle) (*handle)->consumed(data.size());
		};
		cb.on_exit = [this](int) { ended = true; };
		cb.on_error = [this](const Error& e) {
			std::lock_guard lock(mutex);
			error = e.code + ": " + e.message;
		};
		return cb;
	}
	std::string get() {
		std::lock_guard lock(mutex);
		return text;
	}
	bool has(const std::string& what) { return get().find(what) != std::string::npos; }
};

void test_latency() {
	LatencyMeter m;
	CHECK(!m.known());
	CHECK(m.text().empty());
	m.add(40);
	m.add(60);
	m.add(50);
	CHECK(m.known() && m.median() == 50);
	CHECK(m.level() == LatencyMeter::Level::Good);
	CHECK(m.text() == "50 ms");
	for (int i = 0; i < 10; ++i) m.add(420);
	CHECK(m.median() == 420 && m.level() == LatencyMeter::Level::Slow);
	m.add(-1); // no answer
	CHECK(m.level() == LatencyMeter::Level::Lost && m.text() == "no answer");
	m.add(120);
	CHECK(m.level() != LatencyMeter::Level::Lost);
	m.reset();
	CHECK(!m.known());
	// the interval backs off while nothing changes, and never polls fast
	CHECK(LatencyMeter::interval_seconds(0) == 30 && LatencyMeter::interval_seconds(10) == 120);
}

#ifndef _WIN32
void test_persistent(const fs::path& dir) {
	const fs::path remote_home = dir / "remote-home";
	fs::create_directories(remote_home / "acme");
	std::atomic<int> installs{ 0 };
	auto connection = Connection::create(*Target::parse("acme-dev"), local_transport(remote_home, 1, &installs));
	connection->connect();
	CHECK(wait_until([&] { return connection->connected() || connection->state() == Connection::State::Error; }, 30000ms));
	if (!connection->connected()) {
		std::fprintf(stderr, "connection failed: %s\n", connection->detail().c_str());
		CHECK(false);
		return;
	}
	const ServerInfo info = connection->info();
	CHECK(info.persist && info.keep_minutes == 1);
	CHECK(!info.stale);
	CHECK(info.exe_size > 0);
	// the latency: a ping answered
	const auto rtt = connection->ping();
	CHECK(rtt.has_value() && rtt->count() < 2000);

	auto host = make_remote_host(connection);
	Screen screen;
	std::shared_ptr<ProcessHandle> shell;
	SpawnSpec spec;
	spec.argv = { "/bin/sh" };
	spec.cwd = files::generic(remote_home / "acme");
	spec.pty = true;
	spec.persist = true;
	spec.rows = 30;
	spec.cols = 100;
	spec.env = { "PS1=$ " };
	shell = host->spawn(spec, screen.callbacks(&shell));
	CHECK(shell != nullptr);
	shell->write("echo first-$((40+2))\n");
	CHECK(wait_until([&] { return screen.has("first-42"); }));

	// the host keeps it
	std::vector<TerminalSession> sessions;
	std::atomic<bool> listed{ false };
	host->terminal_sessions([&](Result<std::vector<TerminalSession>> r) {
		if (r.ok()) sessions = r.value;
		listed = true;
	});
	CHECK(wait_until([&] { return listed.load(); }));
	CHECK(sessions.size() == 1 && sessions[0].attached && !sessions[0].exited);
	const std::string session = sessions.empty() ? std::string() : sessions[0].session;

	// the network drops while the shell is busy: what it prints meanwhile waits on the host
	shell->write("sleep 1; echo while-$((1+1))-away\n");
	std::this_thread::sleep_for(100ms);
	connection->drop_transport_for_test();
	CHECK(wait_until([&] { return screen.has("connection lost: reconnecting"); }, 10000ms));
	CHECK(wait_until([&] { return connection->connected() && connection->generation() == 2; }, 30000ms));
	CHECK(wait_until([&] { return screen.has("while-2-away"); }, 15000ms));
	CHECK(screen.has("[reattached]"));
	CHECK(!screen.ended);
	// the same shell: its variables are still there; nothing was replayed twice
	shell->write("X=kept; echo var-$X\n");
	CHECK(wait_until([&] { return screen.has("var-kept"); }));
	CHECK(count_of(screen.get(), "first-42") == 1);
	CHECK(count_of(screen.get(), "while-2-away") == 1);
	CHECK(installs == 1); // the reconnect did not reinstall

	// another editor (a restart) takes the terminal: the scrollback comes first
	auto second = Connection::create(*Target::parse("acme-dev"), local_transport(remote_home, 1));
	second->connect();
	CHECK(wait_until([&] { return second->connected(); }, 30000ms));
	auto host2 = make_remote_host(second);
	Screen screen2;
	std::shared_ptr<ProcessHandle> again;
	again = host2->attach(session, 30, 100, screen2.callbacks(&again));
	CHECK(again != nullptr);
	CHECK(wait_until([&] { return screen2.has("first-42") && screen2.has("var-kept"); }));
	again->write("echo from-$((2*3))-second\n");
	CHECK(wait_until([&] { return screen2.has("from-6-second"); }));
	// an unknown session: a clear error
	Screen nothing;
	auto missing = host2->attach("0000000000000000", 24, 80, nothing.callbacks());
	CHECK(wait_until([&] { return nothing.ended.load(); }));
	CHECK(nothing.error.find("ended on the host") != std::string::npos);

	// closed by the user: not kept
	again->kill();
	listed = false;
	host2->terminal_sessions([&](Result<std::vector<TerminalSession>> r) {
		sessions = r.ok() ? r.value : std::vector<TerminalSession>{ { "error" } };
		listed = true;
	});
	CHECK(wait_until([&] { return listed.load(); }));
	CHECK(wait_until([&] {
		listed = false;
		host2->terminal_sessions([&](Result<std::vector<TerminalSession>> r) {
			sessions = r.ok() ? r.value : std::vector<TerminalSession>{ { "error" } };
			listed = true;
		});
		return wait_until([&] { return listed.load(); }, 2000ms) && sessions.empty();
	}, 10000ms));

	// the persistent server stops when asked (and with no client nor terminal it would by itself)
	shell.reset();
	again.reset();
	const Reply bye = second->call("shutdown", Json::object({ { "server", true } }));
	CHECK(bye.ok());
	connection->disconnect();
	second->disconnect();
	CHECK(wait_until([&] {
		const ProcessResult r = Process::run({ "pgrep", "-f", files::generic(remote_home) + ".*--mux=" }, dir);
		return r.started && r.exit_code == 1; // none
	}, 10000ms));
}

void test_stale(const fs::path& dir) {
	// the server installed is another version of the same protocol: it works, flagged stale
	const fs::path remote_home = dir / "stale-home";
	fs::create_directories(remote_home);
	std::atomic<int> installs{ 0 };
	ConnectOptions o = local_transport(remote_home, 0, &installs);
	o.version = "v0.0.1-old"; // the folder the bootstrap uses; the binary in it says version()
	auto c = Connection::create(*Target::parse("acme-dev"), o);
	c->connect();
	CHECK(wait_until([&] { return c->connected() || c->state() == Connection::State::Error; }, 30000ms));
	CHECK(c->connected());
	CHECK(installs == 1); // installed once, not reinstalled in a loop
	const ServerInfo info = c->info();
	CHECK(info.stale && info.stale_why.find("v0.0.1-old") != std::string::npos);
	CHECK(!info.persist);
	// "Update Server": a forced reinstall (the same binary here: still stale, but installed again)
	c->reinstall();
	CHECK(wait_until([&] { return c->connected() && c->generation() >= 1; }, 30000ms));
	CHECK(installs == 2);
	c->disconnect();
}
#endif

// the routines service of the host, driven over the connection (daemon/*): a routine of the remote
// folder run there by the fake claude; its result comes back over the bridge while connected, and
// waits in the host's inbox while not
void test_routines(const fs::path& dir) {
	const fs::path remote_home = dir / "routines-home";
	const fs::path bin = dir / "routines-bin";
	const fs::path acme = remote_home / "acme";
	fs::create_directories(acme / ".claude");
	fs::create_directories(bin);
	fs::copy_file(fs::path(FAKES_DIR) / "fake_claude.py", bin / "claude", fs::copy_options::overwrite_existing);
	fs::permissions(bin / "claude", fs::perms::owner_all, fs::perm_options::add);
	files::write(acme / ".claude" / "editor-routines.toml",
		"[[routine]]\nname = \"Nightly notes\"\ntrigger = \"schedule\"\nwhen = \"daily 03:00\"\nprompt = \"Summarize the day\"\nmode = \"draft\"\n"
		"catch_up = false\nenabled = true\n");
	ConnectOptions o = local_transport(remote_home, 0);
	const char* path = std::getenv("PATH");
	o.transport.insert(o.transport.begin() + 1, "PATH=" + files::generic(bin) + ":" + (path ? path : "/usr/bin:/bin"));
	auto c = Connection::create(*Target::parse("acme-dev"), o);
	// what the host's service tells "the editor": answered as the editor's bridge would
	std::mutex m;
	std::vector<Json> calls;
	c->on_notification([&](const std::string& method, const Json& params, std::string_view) {
		if (method != "ipc/call") return;
		{
			std::lock_guard lock(m);
			calls.push_back(params["message"]);
		}
		c->notify("ipc/reply", Json::object({ { "call", params["call"] }, { "response", Json::object({ { "result", Json::object() } }) } }));
	});
	c->connect();
	CHECK(wait_until([&] { return c->connected(); }, 30000ms));
	Reply r = c->call("daemon/status", Json::object());
	CHECK(r.ok() && !r.result["running"].as_bool());
	// the folders whose routines it runs: the remote folder
	r = c->call("daemon/projects", Json::object({ { "roots", Json::array({ Json(files::generic(acme)) }) } }));
	CHECK(r.ok());
	r = c->call("daemon/start", Json::object(), {}, 20000ms);
	CHECK(r.ok() && r.result["running"].as_bool());
	if (!r.ok()) std::fprintf(stderr, "daemon/start: %s\n", r.error->message.c_str());
	r = c->call("daemon/call", Json::object({ { "method", "state" } }));
	bool listed = false;
	for (const Json& routine : r.result["routines"].items()) listed = listed || routine["name"].as_string() == "Nightly notes";
	CHECK(r.ok() && listed);
	// what the editor may not ask
	r = c->call("daemon/call", Json::object({ { "method", "stop" } }));
	CHECK(!r.ok() && r.error->code == "BADREQ");
	// run now: the result comes back to the connected editor (inbox_add through the bridge)
	r = c->call("daemon/call", Json::object({ { "method", "run_now" }, { "params", Json::object({ { "name", "Nightly notes" } }) } }));
	CHECK(r.ok());
	auto got = [&](const std::string& method) {
		std::lock_guard lock(m);
		for (const Json& call : calls)
			if (call["method"].as_string() == method) return true;
		return false;
	};
	CHECK(wait_until([&] { return got("inbox_add"); }, 30000ms));
	{
		std::lock_guard lock(m);
		for (const Json& call : calls)
			if (call["method"].as_string() == "inbox_add") CHECK(call["params"]["item"]["title"].as_string().find("Nightly notes") != std::string::npos);
	}
	// no editor connected: the service keeps the item; the next connection takes it
	c->disconnect();
	files::write(remote_home / ".config" / "custom_editor" / "inbox.json",
		"{\"items\":[{\"id\":\"routine:offline-1\",\"kind\":\"result\",\"title\":\"Nightly notes: done\",\"time\":1}],\"dismissed\":[]}");
	auto again = Connection::create(*Target::parse("acme-dev"), o);
	again->connect();
	CHECK(wait_until([&] { return again->connected(); }, 30000ms));
	r = again->call("daemon/inbox.take", Json::object());
	CHECK(r.ok() && r.result["items"].size() == 1 && r.result["items"][0]["id"].as_string() == "routine:offline-1");
	r = again->call("daemon/inbox.take", Json::object());
	CHECK(r.ok() && r.result["items"].size() == 0); // taken once
	r = again->call("daemon/stop", Json::object());
	CHECK(r.ok());
	r = again->call("daemon/status", Json::object());
	CHECK(r.ok() && !r.result["running"].as_bool());
	again->disconnect();
}

} // namespace

int main() {
	std::error_code error;
	fs::path dir = fs::temp_directory_path() / ("ced_remote_mux_" + std::to_string(std::random_device{}()));
	fs::create_directories(dir, error);
	dir = fs::canonical(dir, error);
	test_latency();
#ifndef _WIN32
	test_persistent(dir);
	test_stale(dir);
	test_routines(dir);
#endif
	fs::remove_all(dir, error);
	std::printf("%d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
