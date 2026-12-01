#include "remote/net.hpp"

#include "core/process.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <regex>
#include <sstream>
#include <thread>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace ed::net {

namespace fs = std::filesystem;

namespace {
#ifdef _WIN32
constexpr socket_t kInvalid = static_cast<socket_t>(INVALID_SOCKET);
#else
constexpr socket_t kInvalid = -1;
#endif
#if defined(MSG_NOSIGNAL)
constexpr int MSG_NOSIGNAL_FLAG = MSG_NOSIGNAL;
#else
constexpr int MSG_NOSIGNAL_FLAG = 0;
#endif

// a peer gone never raises SIGPIPE (macOS has no MSG_NOSIGNAL: a socket option instead)
void no_sigpipe(socket_t s) {
#if defined(SO_NOSIGPIPE)
	int one = 1;
	::setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#else
	(void)s;
#endif
}
} // namespace

socket_t invalid_socket() { return kInvalid; }

void init() {
#ifdef _WIN32
	static std::once_flag once;
	std::call_once(once, [] {
		WSADATA data;
		WSAStartup(MAKEWORD(2, 2), &data);
	});
#endif
}

socket_t connect_tcp(const std::string& host, int port, std::string& error) {
	init();
	addrinfo hints{};
	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_STREAM;
	addrinfo* found = nullptr;
	const std::string service = std::to_string(port);
	const std::string name = host.empty() ? std::string("localhost") : host;
	if (getaddrinfo(name.c_str(), service.c_str(), &hints, &found) != 0 || !found) {
		error = "cannot resolve " + name;
		return kInvalid;
	}
	socket_t s = kInvalid;
	for (addrinfo* a = found; a; a = a->ai_next) {
		s = static_cast<socket_t>(::socket(a->ai_family, a->ai_socktype, a->ai_protocol));
		if (s == kInvalid) continue;
		if (::connect(s, a->ai_addr, static_cast<int>(a->ai_addrlen)) == 0) break;
		close_socket(s);
		s = kInvalid;
	}
	freeaddrinfo(found);
	if (s == kInvalid) {
		error = "nothing listens on " + name + ":" + service;
		return kInvalid;
	}
	int one = 1;
	::setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof(one));
	no_sigpipe(s);
	return s;
}

bool send_all(socket_t s, std::string_view data) {
	while (!data.empty()) {
#ifdef _WIN32
		const int n = ::send(s, data.data(), static_cast<int>(std::min<size_t>(data.size(), 1 << 20)), 0);
#else
		const ssize_t n = ::send(s, data.data(), data.size(), MSG_NOSIGNAL_FLAG);
#endif
		if (n <= 0) return false;
		data.remove_prefix(static_cast<size_t>(n));
	}
	return true;
}

long recv_some(socket_t s, char* buffer, size_t size) {
#ifdef _WIN32
	return ::recv(s, buffer, static_cast<int>(size), 0);
#else
	for (;;) {
		const ssize_t n = ::recv(s, buffer, size, 0);
		if (n < 0 && errno == EINTR) continue;
		return static_cast<long>(n);
	}
#endif
}

void shutdown_write(socket_t s) {
#ifdef _WIN32
	::shutdown(s, SD_SEND);
#else
	::shutdown(s, SHUT_WR);
#endif
}

void shutdown_both(socket_t s) {
#ifdef _WIN32
	::shutdown(s, SD_BOTH);
#else
	::shutdown(s, SHUT_RDWR);
#endif
}

void close_socket(socket_t s) {
	if (s == kInvalid) return;
#ifdef _WIN32
	::closesocket(s);
#else
	::close(s);
#endif
}

// ---------------------------------------------------------------------------
//  Listener
// ---------------------------------------------------------------------------

struct Listener::State {
	socket_t socket = kInvalid;
	std::atomic<bool> quit{ false };
	std::thread thread;
};

Listener::~Listener() { stop(); }

bool Listener::start(int port, Accept on_accept, std::string& error) {
	init();
	stop();
	auto state = std::make_shared<State>();
	state->socket = static_cast<socket_t>(::socket(AF_INET, SOCK_STREAM, 0));
	if (state->socket == kInvalid) {
		error = "no socket";
		return false;
	}
	// no SO_REUSEADDR: on BSD / macOS it lets 127.0.0.1:<port> be bound beside a local program on
	// 0.0.0.0:<port>, which would steal that program's local connections
	sockaddr_in address{};
	address.sin_family = AF_INET;
	address.sin_port = htons(static_cast<uint16_t>(port));
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK); // this computer only
	if (::bind(state->socket, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 || ::listen(state->socket, 32) != 0) {
		error = port > 0 ? "port " + std::to_string(port) + " is in use here" : "cannot listen";
		close_socket(state->socket);
		return false;
	}
#ifdef _WIN32
	int length = sizeof(address);
#else
	socklen_t length = sizeof(address);
#endif
	::getsockname(state->socket, reinterpret_cast<sockaddr*>(&address), &length);
	port_ = ntohs(address.sin_port);
	state->thread = std::thread([state, on_accept = std::move(on_accept)] {
		while (!state->quit) {
#ifdef _WIN32
			WSAPOLLFD p{};
			p.fd = state->socket;
			p.events = POLLRDNORM;
			const int ready = WSAPoll(&p, 1, 250);
#else
			pollfd p{};
			p.fd = state->socket;
			p.events = POLLIN;
			const int ready = ::poll(&p, 1, 250);
#endif
			if (state->quit) break;
			if (ready <= 0) continue;
			const socket_t client = static_cast<socket_t>(::accept(state->socket, nullptr, nullptr));
			if (client == kInvalid) continue;
			int one = 1;
			::setsockopt(client, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof(one));
			no_sigpipe(client);
			on_accept(client);
		}
	});
	state_ = std::move(state);
	running_ = true;
	return true;
}

void Listener::stop() {
	if (!state_) return;
	state_->quit = true;
	if (state_->thread.joinable()) state_->thread.join();
	close_socket(state_->socket);
	state_.reset();
	running_ = false;
}

// ---------------------------------------------------------------------------
//  Which ports listen
// ---------------------------------------------------------------------------

namespace {

int hex_digit(char c) {
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

uint64_t parse_hex(std::string_view s) {
	uint64_t v = 0;
	for (char c : s) {
		const int d = hex_digit(c);
		if (d < 0) break;
		v = v * 16 + static_cast<uint64_t>(d);
	}
	return v;
}

// /proc/net/tcp's address: "0100007F" (IPv4, little-endian words) or 32 hex digits (IPv6)
std::string proc_address(std::string_view hex) {
	if (hex.size() == 8) {
		const uint64_t v = parse_hex(hex);
		return std::to_string(v & 0xFF) + "." + std::to_string((v >> 8) & 0xFF) + "." + std::to_string((v >> 16) & 0xFF) + "." +
			std::to_string((v >> 24) & 0xFF);
	}
	if (hex == std::string(32, '0')) return "::";
	if (hex == "00000000000000000000000001000000") return "::1";
	if (hex.size() == 32 && hex.substr(0, 24) == "0000000000000000FFFF0000") return proc_address(hex.substr(24)); // ::ffff:a.b.c.d
	return "::"; // another IPv6 address: shown as "any" (the port is what matters)
}

std::vector<std::string_view> fields(std::string_view line) {
	std::vector<std::string_view> out;
	size_t i = 0;
	while (i < line.size()) {
		while (i < line.size() && std::isspace(static_cast<unsigned char>(line[i]))) ++i;
		const size_t start = i;
		while (i < line.size() && !std::isspace(static_cast<unsigned char>(line[i]))) ++i;
		if (i > start) out.push_back(line.substr(start, i - start));
	}
	return out;
}

template <class F>
void each_line(std::string_view text, F f) {
	size_t start = 0;
	while (start < text.size()) {
		size_t end = text.find('\n', start);
		if (end == std::string_view::npos) end = text.size();
		std::string_view line = text.substr(start, end - start);
		if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
		f(line);
		start = end + 1;
	}
}

// "127.0.0.1:8080", "[::1]:8080", "*:8080", "[::]:3000" -> address, port
bool split_address(std::string_view text, std::string& address, int& port) {
	const size_t colon = text.rfind(':');
	if (colon == std::string_view::npos || colon + 1 >= text.size()) return false;
	port = std::atoi(std::string(text.substr(colon + 1)).c_str());
	address = std::string(text.substr(0, colon));
	if (address.size() >= 2 && address.front() == '[' && address.back() == ']') address = address.substr(1, address.size() - 2);
	return port > 0 && port < 65536;
}

void unique_by_port(std::vector<ListeningPort>& ports) {
	std::sort(ports.begin(), ports.end(), [](const ListeningPort& a, const ListeningPort& b) {
		if (a.port != b.port) return a.port < b.port;
		return a.pid > b.pid; // one with a known process first
	});
	ports.erase(std::unique(ports.begin(), ports.end(), [](const ListeningPort& a, const ListeningPort& b) { return a.port == b.port; }), ports.end());
}

[[maybe_unused]] std::string read_small(const fs::path& path) {
	std::ifstream in(path, std::ios::binary);
	if (!in) return {};
	std::ostringstream s;
	s << in.rdbuf();
	return s.str();
}

} // namespace

std::vector<ProcNetEntry> parse_proc_net_tcp(std::string_view text) {
	std::vector<ProcNetEntry> out;
	bool header = true;
	each_line(text, [&](std::string_view line) {
		if (header) {
			header = false;
			return;
		}
		const auto f = fields(line);
		// sl local_address rem_address st tx:rx tr:when retrnsmt uid timeout inode
		if (f.size() < 10 || f[3] != "0A") return;
		const size_t colon = f[1].find(':');
		if (colon == std::string_view::npos) return;
		ProcNetEntry e;
		e.address = proc_address(f[1].substr(0, colon));
		e.port = static_cast<int>(parse_hex(f[1].substr(colon + 1)));
		e.inode = std::strtoull(std::string(f[9]).c_str(), nullptr, 10);
		if (e.port > 0) out.push_back(std::move(e));
	});
	return out;
}

std::vector<ListeningPort> parse_lsof(std::string_view text) {
	std::vector<ListeningPort> out;
	long pid = 0;
	std::string command;
	each_line(text, [&](std::string_view line) {
		if (line.empty()) return;
		const char tag = line.front();
		const std::string_view value = line.substr(1);
		if (tag == 'p') {
			pid = std::atol(std::string(value).c_str());
			command.clear();
		} else if (tag == 'c') {
			command = std::string(value);
		} else if (tag == 'n') {
			ListeningPort p;
			if (!split_address(value, p.address, p.port)) return;
			p.pid = pid;
			p.process = command;
			out.push_back(std::move(p));
		}
	});
	unique_by_port(out);
	return out;
}

std::vector<ListeningPort> parse_netstat(std::string_view text) {
	std::vector<ListeningPort> out;
	each_line(text, [&](std::string_view line) {
		const auto f = fields(line);
		// Proto  Local Address  Foreign Address  State  PID
		if (f.size() < 5 || f[0] != "TCP" || f[3] != "LISTENING") return;
		ListeningPort p;
		if (!split_address(f[1], p.address, p.port)) return;
		p.pid = std::atol(std::string(f[4]).c_str());
		out.push_back(std::move(p));
	});
	unique_by_port(out);
	return out;
}

std::vector<ListeningPort> listening_ports() {
	std::vector<ListeningPort> out;
#if defined(__linux__)
	std::map<uint64_t, ProcNetEntry> by_inode;
	for (const char* file : { "/proc/net/tcp", "/proc/net/tcp6" }) {
		for (ProcNetEntry& e : parse_proc_net_tcp(read_small(file))) by_inode[e.inode] = e;
	}
	// the owners: our own processes' sockets (another user's stay without a pid)
	std::map<uint64_t, long> owner;
	std::error_code error;
	for (fs::directory_iterator it("/proc", error), end; !error && it != end; it.increment(error)) {
		const std::string name = it->path().filename().string();
		if (name.empty() || !std::all_of(name.begin(), name.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)); })) continue;
		std::error_code e2;
		for (fs::directory_iterator fd(it->path() / "fd", e2), fend; !e2 && fd != fend; fd.increment(e2)) {
			std::error_code e3;
			const std::string target = fs::read_symlink(fd->path(), e3).string();
			if (e3 || !target.starts_with("socket:[")) continue;
			const uint64_t inode = std::strtoull(target.c_str() + 8, nullptr, 10);
			if (by_inode.contains(inode)) owner[inode] = std::atol(name.c_str());
		}
	}
	for (const auto& [inode, e] : by_inode) {
		ListeningPort p;
		p.port = e.port;
		p.address = e.address;
		if (const auto o = owner.find(inode); o != owner.end()) {
			p.pid = o->second;
			std::string comm = read_small("/proc/" + std::to_string(p.pid) + "/comm");
			while (!comm.empty() && (comm.back() == '\n' || comm.back() == '\r')) comm.pop_back();
			p.process = comm;
		}
		out.push_back(std::move(p));
	}
	unique_by_port(out);
#elif defined(__APPLE__)
	const ProcessResult r = Process::run({ "/usr/sbin/lsof", "-nP", "-iTCP", "-sTCP:LISTEN", "-Fpcn" }, fs::path("/"));
	if (r.started) out = parse_lsof(r.out);
#elif defined(_WIN32)
	const ProcessResult r = Process::run({ "netstat", "-ano", "-p", "TCP" }, fs::temp_directory_path());
	if (r.started) out = parse_netstat(r.out);
#endif
	return out;
}

std::vector<int> ports_in_output(std::string_view line) {
	std::vector<int> out;
	if (line.size() > 2000) return out;
	std::string lower(line);
	for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	// a cheap look first: most lines say nothing of the kind
	if (lower.find("listen") == std::string::npos && lower.find("http") == std::string::npos && lower.find("port") == std::string::npos &&
		lower.find("serving") == std::string::npos && lower.find("started") == std::string::npos)
		return out;
	static const std::regex patterns[] = {
		// "http://localhost:3000/", "https://127.0.0.1:8443", "http://0.0.0.0:8000", "http://[::]:5000"
		std::regex(R"(https?://(?:localhost|127\.0\.0\.1|0\.0\.0\.0|\[::1?\]|\*|[a-z0-9.-]+):(\d{2,5}))"),
		// "listening on :8080", "listening on 0.0.0.0:3000", "listening at [::]:8080", "listen tcp :8080"
		std::regex(R"(listen(?:ing)?(?: tcp)?(?: on| at)?(?: addr(?:ess)?)?[ =:]+(?:[a-z0-9.\-]*|\[[0-9a-f:]*\]):(\d{2,5}))"),
		// "listening on port 8080", "started on port 8080", "port(s): 8080", "on port 9000"
		std::regex(R"((?:on|at) port[s]?(?:\(s\))?[: ]+(\d{2,5}))"),
		std::regex(R"(port\(s\): (\d{2,5}))"),
		// "Serving HTTP on 0.0.0.0 port 8000"
		std::regex(R"(serving \w+ on [^ ]+ port (\d{2,5}))"),
	};
	for (const std::regex& re : patterns) {
		for (std::sregex_iterator it(lower.begin(), lower.end(), re), end; it != end; ++it) {
			const int port = std::atoi((*it)[1].str().c_str());
			if (port <= 0 || port > 65535 || (port < 1024 && port != 80 && port != 443)) continue;
			if (std::find(out.begin(), out.end(), port) == out.end()) out.push_back(port);
		}
	}
	return out;
}

} // namespace ed::net
