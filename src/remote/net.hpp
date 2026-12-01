// TCP for port forwarding (docs/remote.md, "Port forwarding"): the server connects to a port of
// its machine (net/connect), the editor listens on a local port and carries each accepted
// connection over the existing transport (no extra ssh process). Portable: BSD sockets, Winsock.
//
// Also what tells which TCP ports listen on a machine (net/ports): /proc/net/tcp{,6} on Linux
// (with the owning process from /proc/<pid>/fd), `lsof` on macOS, `netstat -ano` on Windows, and
// the ports a program's output announces ("listening on :8080", "http://localhost:3000").
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ed::net {

#ifdef _WIN32
using socket_t = uintptr_t;
#else
using socket_t = int;
#endif
socket_t invalid_socket();

// once per process (WSAStartup on Windows; SIGPIPE stays ignored elsewhere by the callers)
void init();
// a connected socket to host:port ("localhost" / an address), invalid_socket() with `error`
socket_t connect_tcp(const std::string& host, int port, std::string& error);
// all of `data`; false when the peer went away
bool send_all(socket_t s, std::string_view data);
// up to `size` bytes; 0: the peer closed, < 0: an error
long recv_some(socket_t s, char* buffer, size_t size);
void shutdown_write(socket_t s);
void shutdown_both(socket_t s);
void close_socket(socket_t s);

// A listening socket on 127.0.0.1 with an accept loop on its own thread. `port` 0: any free one.
class Listener {
public:
	using Accept = std::function<void(socket_t accepted)>;
	~Listener();
	// false (with `error`) when the port is taken / cannot listen
	bool start(int port, Accept on_accept, std::string& error);
	void stop();
	int port() const { return port_; }
	bool running() const { return running_; }

private:
	struct State;
	std::shared_ptr<State> state_;
	int port_ = 0;
	bool running_ = false;
};

// ---- which ports listen ----

struct ListeningPort {
	int port = 0;
	std::string address; // "0.0.0.0", "127.0.0.1", "::", "*"
	long pid = 0;        // 0: unknown (another user's)
	std::string process; // its command name ("python3", "java")
	bool operator==(const ListeningPort&) const = default;
};

// /proc/net/tcp or tcp6: the LISTEN entries (state 0A) with their socket inode
struct ProcNetEntry {
	int port = 0;
	std::string address;
	uint64_t inode = 0;
};
std::vector<ProcNetEntry> parse_proc_net_tcp(std::string_view text);
// `lsof -nP -iTCP -sTCP:LISTEN -Fpcn` (p<pid>, c<command>, n<address:port> lines)
std::vector<ListeningPort> parse_lsof(std::string_view text);
// `netstat -ano -p TCP` (Windows): LISTENING lines
std::vector<ListeningPort> parse_netstat(std::string_view text);
// the ports listening on this machine (sorted by port, one entry per port)
std::vector<ListeningPort> listening_ports();

// ports a line of a program's output says it serves: "Listening on :8080", "listening on
// 0.0.0.0:3000", "http://localhost:5173/", "Tomcat started on port(s): 8080 (http)",
// "Serving HTTP on 0.0.0.0 port 8000", "started server on 0.0.0.0:9090". Ports < 1024 but 80
// / 443 and > 65535 are left out.
std::vector<int> ports_in_output(std::string_view line);

} // namespace ed::net
