// Remote development, phase 3 (docs/remote.md): language servers, programs and ports on the
// remote. Pure parts first (which ports listen: /proc/net/tcp, lsof, netstat; the ports a
// program's output announces; the LSP URI mapping), then the whole path over the local
// "transport" (`env HOME=<remote-home> sh -c`, the slim server installed by the bootstrap): a
// fake language server (tests/fakes/fake_lsp.py) on the remote's PATH spoken to through the
// routing with its URIs mapped both ways, a `python3 -m http.server` started on the remote
// (found by net/ports, fetched through a forwarded local port, several connections at once, a
// big body under the credit window), the forwarding's lifecycle (connections counted and closed,
// the port freed on remove, a refused remote port), and LocalHost's connect_tcp.
// No network but 127.0.0.1, no real host, nothing outside a temporary folder.
#include "core/files.hpp"
#include "core/json.hpp"
#include "core/process.hpp"
#include "debug/dap_client.hpp"
#include "lsp/lsp_util.hpp"
#include "remote/connection.hpp"
#include "remote/host.hpp"
#include "remote/net.hpp"
#include "remote/port_forward.hpp"
#include "remote/protocol.hpp"
#include "remote/routing.hpp"
#include "remote/target.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

// dap_client's hand-off to the UI thread (core/raven, not linked here): none is used by the checks
namespace ed {
void post_ui(std::function<void()> task) { task(); }
} // namespace ed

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

void test_pure() {
	// /proc/net/tcp: LISTEN (0A) only; 127.0.0.1:8080 and 0.0.0.0:3000; an ESTABLISHED one left out
	const std::string tcp =
		"  sl  local_address rem_address   st tx_queue rx_queue tr tm->when retrnsmt   uid  timeout inode\n"
		"   0: 0100007F:1F90 00000000:0000 0A 00000000:00000000 00:00000000 00000000  1000        0 41001 1 0000000000000000 100 0 0 10 0\n"
		"   1: 00000000:0BB8 00000000:0000 0A 00000000:00000000 00:00000000 00000000  1000        0 41002 1 0000000000000000 100 0 0 10 0\n"
		"   2: 0100007F:1F90 0100007F:C350 01 00000000:00000000 00:00000000 00000000  1000        0 41003 1 0000000000000000 20 4 30 10 -1\n";
	const auto entries = net::parse_proc_net_tcp(tcp);
	CHECK(entries.size() == 2);
	if (entries.size() == 2) {
		CHECK(entries[0].port == 8080 && entries[0].address == "127.0.0.1" && entries[0].inode == 41001);
		CHECK(entries[1].port == 3000 && entries[1].address == "0.0.0.0" && entries[1].inode == 41002);
	}
	const std::string tcp6 =
		"  sl  local_address                         remote_address                        st tx_queue rx_queue tr tm->when retrnsmt   uid  timeout inode\n"
		"   0: 00000000000000000000000000000000:1F40 00000000000000000000000000000000:0000 0A 00000000:00000000 00:00000000 00000000  1000        0 52001 1\n"
		"   1: 00000000000000000000000001000000:2382 00000000000000000000000000000000:0000 0A 00000000:00000000 00:00000000 00000000  1000        0 52002 1\n";
	const auto entries6 = net::parse_proc_net_tcp(tcp6);
	CHECK(entries6.size() == 2 && entries6[0].port == 8000 && entries6[0].address == "::" && entries6[1].port == 9090 && entries6[1].address == "::1");
	CHECK(net::parse_proc_net_tcp("").empty());

	// lsof -Fpcn: one entry per port (IPv4 and IPv6 of the same port: once), the process named
	const auto lsof = net::parse_lsof("p4242\ncpython3\nn*:8000\nn[::]:8000\np5151\ncjava\nn127.0.0.1:8080\n");
	CHECK(lsof.size() == 2);
	if (lsof.size() == 2) {
		CHECK(lsof[0].port == 8000 && lsof[0].pid == 4242 && lsof[0].process == "python3" && lsof[0].address == "*");
		CHECK(lsof[1].port == 8080 && lsof[1].pid == 5151 && lsof[1].process == "java" && lsof[1].address == "127.0.0.1");
	}
	const auto netstat = net::parse_netstat(
		"\r\nActive Connections\r\n\r\n  Proto  Local Address          Foreign Address        State           PID\r\n"
		"  TCP    0.0.0.0:135            0.0.0.0:0              LISTENING       1032\r\n"
		"  TCP    127.0.0.1:5173         0.0.0.0:0              LISTENING       8800\r\n"
		"  TCP    127.0.0.1:5173         127.0.0.1:50000        ESTABLISHED     8800\r\n");
	CHECK(netstat.size() == 2 && netstat[1].port == 5173 && netstat[1].pid == 8800);

	// the ports a program's output announces
	CHECK(net::ports_in_output("2026/11/30 10:00:01 Listening on :8080") == std::vector<int>{ 8080 });
	CHECK(net::ports_in_output("Server listening on 0.0.0.0:3000") == std::vector<int>{ 3000 });
	CHECK(net::ports_in_output("  ➜  Local:   http://localhost:5173/") == std::vector<int>{ 5173 });
	CHECK(net::ports_in_output("Tomcat started on port(s): 8080 (http) with context path ''") == std::vector<int>{ 8080 });
	CHECK(net::ports_in_output("Serving HTTP on 0.0.0.0 port 8000 (http://0.0.0.0:8000/) ...") == std::vector<int>{ 8000 });
	CHECK(net::ports_in_output("listen tcp :9090: bind: address already in use") == std::vector<int>{ 9090 });
	CHECK(net::ports_in_output("Started Application in 2.1 seconds").empty());
	CHECK(net::ports_in_output("GET /api/items 200 12ms").empty());
	CHECK(net::ports_in_output("listening on :22").empty()); // a system port: not a dev server
	CHECK(net::ports_in_output("https://127.0.0.1:443 and http://localhost:80").size() == 2);

	// the LSP URIs of a remote root
	const std::string prefix = lsp::remote_uri_prefix(fs::path("ssh://acme-dev/srv/acme"));
	CHECK(prefix == "file://ssh://acme-dev");
	CHECK(lsp::to_host_uris(R"({"uri":"file://ssh://acme-dev/srv/acme/main.go"})", prefix) == R"({"uri":"file:///srv/acme/main.go"})");
	CHECK(lsp::to_editor_uris(R"({"uri":"file:///srv/acme/main.go"})", prefix) == R"({"uri":"file://ssh://acme-dev/srv/acme/main.go"})");

	// the debugger's paths on a remote: the editor's URIs out, the adapter's absolute paths in
	CHECK(dap::to_host_paths(R"({"source":{"path":"ssh://acme-dev/srv/acme/main.go"},"program":"ssh://acme-dev/srv/acme/bin/api","cwd":"ssh://acme-dev/srv/acme","x":"ssh://other/a"})",
			  "ssh://acme-dev") == R"({"source":{"path":"/srv/acme/main.go"},"program":"/srv/acme/bin/api","cwd":"/srv/acme","x":"ssh://other/a"})");
	CHECK(dap::to_editor_paths(R"({"stackFrames":[{"source":{"path":"/srv/acme/main.go","name":"main.go"},"line":3}],"text":"/srv/acme"})", "ssh://acme-dev") ==
		R"({"stackFrames":[{"source":{"path":"ssh://acme-dev/srv/acme/main.go","name":"main.go"},"line":3}],"text":"/srv/acme"})");
	CHECK(dap::to_host_paths("{}", "") == "{}");
}

// a port nothing listens on now (taken and given back)
int free_port() {
	net::Listener l;
	std::string error;
	if (!l.start(0, [](net::socket_t s) { net::close_socket(s); }, error)) return 0;
	const int port = l.port();
	l.stop();
	return port;
}

// an HTTP GET of `path` on 127.0.0.1:`port`: the whole answer ("" when it cannot connect)
std::string http_get(int port, const std::string& path) {
	std::string error;
	const net::socket_t s = net::connect_tcp("127.0.0.1", port, error);
	if (s == net::invalid_socket()) return {};
	net::send_all(s, "GET " + path + " HTTP/1.0\r\nHost: localhost\r\n\r\n");
	std::string out, buffer(64 * 1024, '\0');
	for (;;) {
		const long n = net::recv_some(s, buffer.data(), buffer.size());
		if (n <= 0) break;
		out.append(buffer.data(), static_cast<size_t>(n));
	}
	net::close_socket(s);
	return out;
}

#ifndef _WIN32
void copy_executable(const fs::path& from, const fs::path& to) {
	std::string text;
	CHECK(files::read(from, text));
	CHECK(files::write(to, text));
	fs::permissions(to, fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec, fs::perm_options::replace);
}

std::string frame(const std::string& body) { return "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body; }

void test_remote(const fs::path& dir) {
	const fs::path remote_home = dir / "remote-home", bin = dir / "remote-bin", project = remote_home / "acme";
	fs::create_directories(project / "site");
	fs::create_directories(bin);
	copy_executable(fs::path(FAKES_DIR) / "fake_lsp.py", bin / "gopls");
	CHECK(files::write(remote_home / ".profile", "export PATH=" + files::generic(bin) + ":$PATH\n"));
	CHECK(files::write(project / "main.go", "package main\n\nfunc main() { helper() }\n"));
	CHECK(files::write(project / "util.go", "package main\n\nfunc helper() {}\n"));
	CHECK(files::write(project / "site" / "index.html", "<h1>acme</h1>\n"));
	std::string big(3 * 1024 * 1024 + 17, 'x'); // over the 1 MiB credit window: acknowledged as written
	for (size_t i = 0; i < big.size(); i += 4096) big[i] = static_cast<char>('a' + (i / 4096) % 26);
	CHECK(files::write(project / "site" / "big.bin", big));

	ConnectOptions o;
	o.transport = { "env", "HOME=" + files::generic(remote_home), "sh", "-c" };
	o.find_binary = [](const std::string& platform, std::vector<std::string>& looked) {
		looked.push_back(REMOTE_SERVER_BINARY);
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
	CHECK(connection->info().protocol == kProtocolVersion);
	auto host = make_remote_host(connection);
	register_host(host);
	std::thread ui([] { install_routing(); }); // routing installed by another thread: this one may wait
	ui.join();
	const std::string uri = "ssh://acme-dev" + files::generic(project);

	// ---- a language server on the remote, its URIs mapped both ways ----
	{
		const ProcessResult probe = Process::run({ "sh", "-c", "command -v gopls" }, fs::path(uri));
		CHECK(probe.started && probe.exit_code == 0 && probe.out.find(files::generic(bin)) != std::string::npos);
		const std::string prefix = lsp::remote_uri_prefix(fs::path(uri));
		std::mutex m;
		std::condition_variable cv;
		std::string buffer, err;
		std::vector<Json> messages;
		std::atomic<bool> exited{ false };
		std::unique_ptr<Process> server = Process::spawn({ files::generic(bin / "gopls") }, fs::path(uri),
			[&](std::string_view chunk) {
				std::lock_guard lock(m);
				buffer.append(chunk);
				for (;;) {
					const size_t header = buffer.find("Content-Length:");
					const size_t end = buffer.find("\r\n\r\n");
					if (header == std::string::npos || end == std::string::npos) break;
					const size_t length = std::strtoull(buffer.c_str() + header + 15, nullptr, 10);
					if (buffer.size() < end + 4 + length) break;
					// what LspClient does: the host's URIs become the editor's before parsing
					if (auto j = Json::parse(lsp::to_editor_uris(std::string_view(buffer).substr(end + 4, length), prefix))) messages.push_back(*j);
					buffer.erase(0, end + 4 + length);
				}
				cv.notify_all();
			},
			[&](int) { exited = true; }, {},
			[&](std::string_view chunk) {
				std::lock_guard lock(m);
				err.append(chunk);
			});
		CHECK(server != nullptr);
		auto send = [&](const Json& message) { return server && server->write(frame(lsp::to_host_uris(message.dump(), prefix))); };
		auto wait_for = [&](auto pred) {
			std::unique_lock lock(m);
			return cv.wait_for(lock, 20s, [&] {
				for (const Json& j : messages)
					if (pred(j)) return true;
				return false;
			});
		};
		const std::string main_uri = lsp::path_to_uri(fs::path(uri + "/main.go"));
		CHECK(main_uri == "file://ssh://acme-dev" + files::generic(project) + "/main.go");
		CHECK(send(Json::object({ { "jsonrpc", "2.0" }, { "id", 1 }, { "method", "initialize" },
			{ "params", Json::object({ { "rootUri", lsp::path_to_uri(fs::path(uri)) }, { "rootPath", lsp::remote_host_path(fs::path(uri)) } }) } })));
		CHECK(wait_for([](const Json& j) { return j["id"].as_int() == 1 && j["result"]["serverInfo"]["name"].as_string() == "fake-lsp"; }));
		CHECK(send(Json::object({ { "jsonrpc", "2.0" }, { "method", "textDocument/didOpen" },
			{ "params", Json::object({ { "textDocument", Json::object({ { "uri", main_uri }, { "languageId", "go" }, { "version", 1 }, { "text", "package main\n" } }) } }) } })));
		// the diagnostic comes back on the editor's URI; its message shows the server saw the host's
		CHECK(wait_for([&](const Json& j) {
			return j["method"].as_string() == "textDocument/publishDiagnostics" && j["params"]["uri"].as_string() == main_uri &&
				j["params"]["diagnostics"][0]["message"].as_string() == "unused package (seen as file://" + files::generic(project) + "/main.go)";
		}));
		CHECK(send(Json::object({ { "jsonrpc", "2.0" }, { "id", 2 }, { "method", "textDocument/definition" },
			{ "params", Json::object({ { "textDocument", Json::object({ { "uri", main_uri } }) }, { "position", Json::object({ { "line", 2 }, { "character", 16 } }) } }) } })));
		CHECK(wait_for([&](const Json& j) {
			return j["id"].as_int() == 2 && lsp::uri_to_path(j["result"][0]["uri"].as_string()) == fs::path(uri + "/util.go");
		}));
		CHECK(send(Json::object({ { "jsonrpc", "2.0" }, { "id", 3 }, { "method", "textDocument/rename" },
			{ "params", Json::object({ { "textDocument", Json::object({ { "uri", main_uri } }) }, { "position", Json::object({ { "line", 2 }, { "character", 16 } }) }, { "newName", "assist" } }) } })));
		CHECK(wait_for([&](const Json& j) { return j["id"].as_int() == 3 && j["result"]["changes"].has(lsp::path_to_uri(fs::path(uri + "/util.go"))); }));
		send(Json::object({ { "jsonrpc", "2.0" }, { "id", 4 }, { "method", "shutdown" } }));
		send(Json::object({ { "jsonrpc", "2.0" }, { "method", "exit" } }));
		CHECK(wait_until([&] { return exited.load(); }));
		std::lock_guard lock(m);
		CHECK(err.find("fake-lsp: started in " + files::generic(project)) != std::string::npos); // stderr apart, cwd the remote folder
		std::string log;
		CHECK(files::read(remote_home / ".fake-lsp.log", log) && log.find("ssh:") == std::string::npos); // no editor URI reached it
	}

	// ---- a program serving HTTP on the remote: found, forwarded, fetched ----
	const int port = free_port();
	CHECK(port > 0);
	std::mutex om;
	std::string served;
	std::atomic<bool> server_exited{ false };
	SpawnSpec spec;
	spec.argv = { "python3", "-m", "http.server", std::to_string(port), "--bind", "127.0.0.1" };
	spec.cwd = files::generic(project / "site");
	spec.env = { "PYTHONUNBUFFERED=1" };
	SpawnCallbacks cb;
	cb.on_output = [&](std::string_view data) {
		std::lock_guard lock(om);
		served.append(data);
	};
	cb.on_exit = [&](int) { server_exited = true; };
	auto http = host->spawn(spec, cb);
	CHECK(http != nullptr);
	std::vector<net::ListeningPort> listed;
	CHECK(wait_until([&] {
		std::mutex lm;
		std::condition_variable lcv;
		bool done = false;
		host->ports([&](Result<std::vector<net::ListeningPort>> r) {
			std::lock_guard lock(lm);
			if (r.ok()) listed = r.value;
			done = true;
			lcv.notify_all();
		});
		std::unique_lock lock(lm);
		lcv.wait_for(lock, 10s, [&] { return done; });
		return std::any_of(listed.begin(), listed.end(), [&](const net::ListeningPort& p) { return p.port == port; });
	}, 20000ms));
	for (const net::ListeningPort& p : listed)
		if (p.port == port) CHECK(p.process.find("ython") != std::string::npos); // its process named (lsof / /proc)

	{
		PortForwarder forwarder(host);
		std::string error;
		// the "remote" is this machine: a local port of its own (the same number is the server's here;
		// forwarding a port onto itself would loop)
		const int asked = free_port();
		const int local = forwarder.add(port, asked, error);
		CHECK(local == asked);
		CHECK(local > 0);
		CHECK(forwarder.list().size() == 1 && forwarder.list()[0].remote_port == port);
		const std::string page = http_get(local, "/index.html");
		CHECK(page.find("200") != std::string::npos && page.ends_with("<h1>acme</h1>\n"));
		// several connections at once, one of them big
		std::vector<std::thread> clients;
		std::atomic<int> good{ 0 };
		for (int i = 0; i < 4; ++i) {
			clients.emplace_back([&, i] {
				const std::string answer = http_get(local, i == 0 ? "/big.bin" : "/index.html");
				if (i == 0 ? answer.ends_with(big) : answer.ends_with("<h1>acme</h1>\n")) ++good;
			});
		}
		for (std::thread& t : clients) t.join();
		CHECK(good == 4);
		// every connection closed on both sides: none left open, all counted
		CHECK(wait_until([&] { return !forwarder.list().empty() && forwarder.list()[0].open == 0; }));
		if (!forwarder.list().empty()) {
			CHECK(forwarder.list()[0].accepted == 5);
			CHECK(forwarder.list()[0].bytes_in > big.size());
		}
		// the same remote port again: the same local one
		CHECK(forwarder.add(port, 0, error) == local);
		// a remote port nothing listens on: the local client sees the connection end at once
		const int dead = free_port();
		const int dead_local = forwarder.add(dead, free_port(), error);
		CHECK(dead_local > 0);
		CHECK(http_get(dead_local, "/").empty());
		forwarder.remove(dead);
		// removed: the local port is free again (nothing listens)
		forwarder.remove(port);
		CHECK(forwarder.list().empty());
		std::string refused;
		const net::socket_t s = net::connect_tcp("127.0.0.1", local, refused);
		CHECK(s == net::invalid_socket());
		net::close_socket(s);
		// a local port asked for, taken: said so
		net::Listener taken;
		CHECK(taken.start(0, [](net::socket_t x) { net::close_socket(x); }, error));
		CHECK(forwarder.add(port, taken.port(), error) == 0 && error.find("in use") != std::string::npos);
		CHECK(forwarder.add(port, free_port(), error) > 0);
	} // the forwarder goes with its listeners and connections

	// LocalHost: the same connect_tcp in this process
	{
		std::mutex lm;
		std::string got;
		std::atomic<bool> closed{ false };
		SpawnCallbacks lcb;
		lcb.on_output = [&](std::string_view d) {
			std::lock_guard lock(lm);
			got.append(d);
		};
		lcb.on_exit = [&](int) { closed = true; };
		auto local = local_host()->connect_tcp("127.0.0.1", port, lcb);
		CHECK(local != nullptr);
		if (local) {
			CHECK(local->write("GET /index.html HTTP/1.0\r\n\r\n"));
			CHECK(wait_until([&] { return closed.load(); }));
			std::lock_guard lock(lm);
			CHECK(got.ends_with("<h1>acme</h1>\n"));
		}
		SpawnCallbacks rcb;
		std::atomic<bool> errored{ false };
		rcb.on_error = [&](const Error&) { errored = true; };
		CHECK(local_host()->connect_tcp("127.0.0.1", free_port(), rcb) == nullptr && errored);
	}

	http->kill();
	CHECK(wait_until([&] { return server_exited.load(); }));
	{
		// what it printed: its port announced (what the Ports sheet picks up from a Run target), the requests
		std::lock_guard lock(om);
		const size_t at = served.find("Serving HTTP");
		CHECK(at != std::string::npos);
		if (at != std::string::npos) CHECK(net::ports_in_output(served.substr(at, served.find('\n', at) - at)) == std::vector<int>{ port });
		CHECK(served.find("GET /index.html") != std::string::npos);
	}
	unregister_host("ssh://acme-dev");
	host.reset();
	connection->disconnect();
}
#endif

} // namespace

int main() {
	std::error_code error;
	fs::path dir = fs::temp_directory_path() / ("ced_remote_dev_" + std::to_string(std::random_device{}()));
	fs::create_directories(dir, error);
	dir = fs::canonical(dir, error);
	net::init();
	test_pure();
#ifndef _WIN32
	test_remote(dir);
#endif
	fs::remove_all(dir, error);
	std::printf("%d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
