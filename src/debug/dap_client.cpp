#include "debug/dap_client.hpp"

#include "core/process.hpp"
#include "remote/host.hpp"
#include "core/raven.hpp"

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
using socket_t = SOCKET;
constexpr socket_t kNoSocket = INVALID_SOCKET;
#else
#include <netdb.h>
#include <sys/socket.h>
#include <unistd.h>
using socket_t = int;
constexpr socket_t kNoSocket = -1;
#endif

namespace ed::dap {

// ---------------------------------------------------------------------------
//  Transports
// ---------------------------------------------------------------------------

class Transport {
public:
	virtual ~Transport() = default;
	virtual bool write(std::string_view data) = 0;
	virtual void close() = 0;
	virtual bool alive() const = 0;
};

namespace {

// a port of a remote target, carried over its connection (remote::Host::connect_tcp)
class HostTransport final : public Transport {
public:
	explicit HostTransport(std::shared_ptr<remote::ProcessHandle> handle, std::shared_ptr<std::atomic<bool>> open)
		: handle_(std::move(handle)), open_(std::move(open)) {}
	~HostTransport() override { close(); }
	bool write(std::string_view data) override { return *open_ && handle_->write(data); }
	void close() override {
		if (handle_) handle_->kill();
	}
	bool alive() const override { return *open_; }

private:
	std::shared_ptr<remote::ProcessHandle> handle_;
	std::shared_ptr<std::atomic<bool>> open_;
};

class ProcessTransport final : public Transport {
public:
	explicit ProcessTransport(std::unique_ptr<Process> process) : process_(std::move(process)) {}
	bool write(std::string_view data) override { return process_->write(data); }
	void close() override { process_->terminate(); }
	bool alive() const override { return process_->running(); }

private:
	std::unique_ptr<Process> process_;
};

class SocketTransport final : public Transport {
public:
	SocketTransport(socket_t socket, std::function<void(std::string_view)> on_data, std::function<void()> on_closed)
		: socket_(socket), alive_(true) {
		reader_ = std::thread([this, on_data = std::move(on_data), on_closed = std::move(on_closed)] {
			char buffer[16384];
			for (;;) {
				const auto n = recv(socket_, buffer, sizeof(buffer), 0);
				if (n <= 0) break;
				on_data(std::string_view(buffer, static_cast<size_t>(n)));
			}
			alive_ = false;
			on_closed();
		});
	}
	~SocketTransport() override {
		close();
		if (reader_.joinable()) reader_.join();
#ifdef _WIN32
		closesocket(socket_);
#else
		::close(socket_);
#endif
	}
	bool write(std::string_view data) override {
		std::lock_guard lock(mutex_);
		size_t done = 0;
		while (alive_ && done < data.size()) {
			const auto n = send(socket_, data.data() + done, static_cast<int>(data.size() - done), 0);
			if (n <= 0) return false;
			done += static_cast<size_t>(n);
		}
		return done == data.size();
	}
	void close() override {
		if (alive_) {
#ifdef _WIN32
			shutdown(socket_, SD_BOTH);
#else
			shutdown(socket_, SHUT_RDWR);
#endif
		}
	}
	bool alive() const override { return alive_; }

private:
	socket_t socket_;
	std::atomic<bool> alive_;
	std::thread reader_;
	std::mutex mutex_;
};

socket_t connect_socket(const std::string& host, int port, std::string& error) {
#ifdef _WIN32
	static const bool started = [] {
		WSADATA data;
		return WSAStartup(MAKEWORD(2, 2), &data) == 0;
	}();
	if (!started) {
		error = "cannot start Winsock";
		return kNoSocket;
	}
#endif
	addrinfo hints{};
	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_STREAM;
	addrinfo* list = nullptr;
	const std::string service = std::to_string(port);
	if (getaddrinfo(host.empty() ? "127.0.0.1" : host.c_str(), service.c_str(), &hints, &list) != 0) {
		error = "cannot resolve " + host;
		return kNoSocket;
	}
	socket_t s = kNoSocket;
	for (addrinfo* a = list; a; a = a->ai_next) {
		s = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
		if (s == kNoSocket) continue;
		if (connect(s, a->ai_addr, static_cast<int>(a->ai_addrlen)) == 0) break;
#ifdef _WIN32
		closesocket(s);
#else
		::close(s);
#endif
		s = kNoSocket;
	}
	freeaddrinfo(list);
	if (s == kNoSocket) error = "cannot connect to " + host + ":" + service;
	return s;
}

} // namespace

// ---------------------------------------------------------------------------
//  Framing: "Content-Length: N\r\n\r\n" + N bytes of JSON
// ---------------------------------------------------------------------------

struct DapClient::Inbox {
	std::weak_ptr<DapClient> owner;
	std::string buffer; // reader thread only

	void feed(std::string_view chunk) {
		buffer.append(chunk);
		for (;;) {
			const size_t header_end = buffer.find("\r\n\r\n");
			if (header_end == std::string::npos) return;
			size_t length = 0;
			bool found = false;
			size_t line = 0;
			while (line < header_end) {
				size_t next = buffer.find("\r\n", line);
				if (next == std::string::npos || next > header_end) next = header_end;
				constexpr std::string_view key = "Content-Length:";
				if (buffer.compare(line, key.size(), key) == 0) {
					length = static_cast<size_t>(std::strtoull(buffer.c_str() + line + key.size(), nullptr, 10));
					found = true;
				}
				line = next + 2;
			}
			if (!found) {
				// garbage before a header (an adapter printing to stdout): drop it
				buffer.erase(0, header_end + 4);
				continue;
			}
			if (buffer.size() < header_end + 4 + length) return;
			std::string body = buffer.substr(header_end + 4, length);
			buffer.erase(0, header_end + 4 + length);
			post_ui([owner = owner, body = std::move(body)] {
				if (auto client = owner.lock()) client->deliver(body);
			});
		}
	}

	void closed(std::string reason) {
		post_ui([owner = owner, reason = std::move(reason)] {
			if (auto client = owner.lock(); client && client->on_exit_) {
				auto on_exit = client->on_exit_;
				client->pending_.clear();
				on_exit(reason);
			}
		});
	}
};

DapClient::DapClient(EventFn on_event, ExitFn on_exit) : on_event_(std::move(on_event)), on_exit_(std::move(on_exit)) {}

DapClient::~DapClient() {
	// the reader thread holds only the inbox: no callback reaches a dead client
	on_exit_ = nullptr;
	transport_.reset();
}

bool DapClient::start_process(const std::vector<std::string>& command, const fs::path& cwd) {
	inbox_ = std::make_shared<Inbox>();
	inbox_->owner = weak_from_this();
	auto inbox = inbox_;
	auto process = Process::spawn(
		command, cwd, [inbox](std::string_view chunk) { inbox->feed(chunk); },
		[inbox](int code) { inbox->closed("the adapter exited (code " + std::to_string(code) + ")"); });
	if (!process) return false;
	transport_ = std::make_unique<ProcessTransport>(std::move(process));
	return true;
}

bool DapClient::connect_tcp(const std::string& host, int port, std::string& error) {
	const socket_t s = connect_socket(host, port, error);
	if (s == kNoSocket) return false;
	inbox_ = std::make_shared<Inbox>();
	inbox_->owner = weak_from_this();
	auto inbox = inbox_;
	transport_ = std::make_unique<SocketTransport>(
		s, [inbox](std::string_view chunk) { inbox->feed(chunk); }, [inbox] { inbox->closed("the connection closed"); });
	return true;
}

bool DapClient::connect_remote(const std::shared_ptr<remote::Host>& host, int port) {
	if (!host) return false;
	inbox_ = std::make_shared<Inbox>();
	inbox_->owner = weak_from_this();
	auto inbox = inbox_;
	auto open = std::make_shared<std::atomic<bool>>(true);
	auto handle_ref = std::make_shared<std::weak_ptr<remote::ProcessHandle>>();
	remote::SpawnCallbacks cb;
	cb.on_output = [inbox, handle_ref](std::string_view data) {
		inbox->feed(data);
		if (auto h = handle_ref->lock()) h->consumed(data.size());
	};
	cb.on_exit = [inbox, open](int) {
		*open = false;
		inbox->closed("the connection closed");
	};
	cb.on_error = [inbox, open](const remote::Error& e) {
		*open = false;
		inbox->closed("cannot connect: " + e.message);
	};
	auto handle = host->connect_tcp("127.0.0.1", port, std::move(cb));
	if (!handle) return false;
	*handle_ref = handle;
	transport_ = std::make_unique<HostTransport>(std::move(handle), open);
	return true;
}

namespace {
std::string replace_quoted(std::string_view text, std::string_view from, std::string_view to) {
	std::string out;
	out.reserve(text.size());
	size_t i = 0;
	while (i < text.size()) {
		const size_t at = text.find(from, i);
		if (at == std::string_view::npos) break;
		out.append(text.substr(i, at - i));
		out.append(to);
		i = at + from.size();
	}
	out.append(text.substr(std::min(i, text.size())));
	return out;
}
} // namespace

std::string to_host_paths(std::string_view json, std::string_view base) {
	if (base.empty()) return std::string(json);
	return replace_quoted(json, "\"" + std::string(base) + "/", "\"/");
}

std::string to_editor_paths(std::string_view json, std::string_view base) {
	if (base.empty()) return std::string(json);
	std::string out(json);
	for (const char* key : { "path", "program", "cwd", "file" }) {
		const std::string k = "\"" + std::string(key) + "\":\"/";
		out = replace_quoted(out, k, "\"" + std::string(key) + "\":\"" + std::string(base) + "/");
	}
	return out;
}

bool DapClient::connected() const { return transport_ && transport_->alive(); }

void DapClient::close() {
	pending_.clear();
	if (transport_) transport_->close();
}

void DapClient::request(const std::string& command, Json arguments, ResponseFn on_response) {
	if (!transport_) return;
	const int seq = seq_++;
	Json message = Json::object();
	message.set("seq", seq);
	message.set("type", "request");
	message.set("command", command);
	if (!arguments.is_null()) message.set("arguments", std::move(arguments));
	const std::string body = to_host_paths(message.dump(), remote_base_);
	if (on_response) pending_[seq] = { command, std::move(on_response) };
	if (!transport_->write("Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body)) {
		if (auto it = pending_.find(seq); it != pending_.end()) {
			auto fn = std::move(it->second.second);
			pending_.erase(it);
			fn(false, Json(), "the adapter is not running");
		}
	}
}

// Requests from the adapter (runInTerminal, startDebugging): not supported, said politely.
void DapClient::respond(int request_seq, const std::string& command, bool success) {
	Json message = Json::object();
	message.set("seq", seq_++);
	message.set("type", "response");
	message.set("request_seq", request_seq);
	message.set("command", command);
	message.set("success", success);
	if (!success) message.set("message", "not supported by Custom Editor");
	const std::string body = message.dump();
	if (transport_) transport_->write("Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body);
}

void DapClient::deliver(const std::string& text) {
	const Json message = Json::parse(remote_base_.empty() ? text : to_editor_paths(text, remote_base_)).value_or(Json());
	const std::string& type = message["type"].as_string();
	if (type == "response") {
		const auto it = pending_.find(message["request_seq"].as_int(-1));
		if (it == pending_.end()) return;
		auto fn = std::move(it->second.second);
		pending_.erase(it);
		if (fn) fn(message["success"].as_bool(), message["body"], message["message"].as_string());
	} else if (type == "event") {
		if (on_event_) on_event_(message["event"].as_string(), message["body"]);
	} else if (type == "request") {
		respond(message["seq"].as_int(), message["command"].as_string(), false);
	}
}

} // namespace ed::dap
