#include "core/ipc.hpp"

#include "core/brand.hpp"
#include "core/files.hpp"

#include <cstdlib>
#include <cstring>
#include <format>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace ed::ipc {

namespace {

constexpr size_t kMaxLine = 16u * 1024u * 1024u; // a line longer than this closes the connection

#ifdef _WIN32

std::wstring widen(std::string_view s) {
	if (s.empty()) return {};
	const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
	std::wstring w(static_cast<size_t>(n), L'\0');
	MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
	return w;
}

// overlapped handles: a read can wait while another thread writes (synchronous pipe
// handles serialize every operation, so a pending read would block the answer)
class PipeConnection final : public Connection {
public:
	explicit PipeConnection(HANDLE pipe) : pipe_(pipe) {
		stop_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
		read_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
		write_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	}
	~PipeConnection() override {
		stop();
		if (pipe_ != INVALID_HANDLE_VALUE) CloseHandle(pipe_);
		for (HANDLE h : { stop_event_, read_event_, write_event_ }) {
			if (h) CloseHandle(h);
		}
	}

	bool read_line(std::string& line) override {
		while (true) {
			if (const size_t nl = buffer_.find('\n'); nl != std::string::npos) {
				line = buffer_.substr(0, nl);
				buffer_.erase(0, nl + 1);
				if (!line.empty() && line.back() == '\r') line.pop_back();
				return true;
			}
			if (buffer_.size() > kMaxLine) return false;
			char chunk[16384];
			OVERLAPPED ov{};
			ov.hEvent = read_event_;
			ResetEvent(read_event_);
			DWORD got = 0;
			if (!ReadFile(pipe_, chunk, sizeof(chunk), &got, &ov)) {
				if (GetLastError() != ERROR_IO_PENDING) return false;
				const HANDLE waits[2] = { read_event_, stop_event_ };
				if (WaitForMultipleObjects(2, waits, FALSE, INFINITE) != WAIT_OBJECT_0) {
					CancelIoEx(pipe_, &ov);
					GetOverlappedResult(pipe_, &ov, &got, TRUE);
					return false;
				}
				if (!GetOverlappedResult(pipe_, &ov, &got, FALSE)) return false;
			}
			if (got == 0) return false;
			buffer_.append(chunk, got);
		}
	}

	bool write_line(std::string_view text) override {
		std::lock_guard lock(write_mutex_);
		std::string data(text);
		data += '\n';
		size_t sent = 0;
		while (sent < data.size()) {
			OVERLAPPED ov{};
			ov.hEvent = write_event_;
			ResetEvent(write_event_);
			DWORD wrote = 0;
			if (!WriteFile(pipe_, data.data() + sent, static_cast<DWORD>(data.size() - sent), &wrote, &ov)) {
				if (GetLastError() != ERROR_IO_PENDING) return false;
				if (!GetOverlappedResult(pipe_, &ov, &wrote, TRUE)) return false;
			}
			if (wrote == 0) return false;
			sent += wrote;
		}
		return true;
	}

	void stop() override {
		if (stop_event_) SetEvent(stop_event_);
	}

private:
	HANDLE pipe_ = INVALID_HANDLE_VALUE;
	HANDLE stop_event_ = nullptr, read_event_ = nullptr, write_event_ = nullptr;
	std::mutex write_mutex_;
	std::string buffer_;
};

#else

class SocketConnection final : public Connection {
public:
	explicit SocketConnection(int fd) : fd_(fd) {
		if (::pipe(wake_) != 0) wake_[0] = wake_[1] = -1;
#ifdef SO_NOSIGPIPE
		int one = 1;
		setsockopt(fd_, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
	}
	~SocketConnection() override {
		stop();
		::close(fd_);
		if (wake_[0] >= 0) ::close(wake_[0]);
		if (wake_[1] >= 0) ::close(wake_[1]);
	}

	bool read_line(std::string& line) override {
		while (true) {
			if (const size_t nl = buffer_.find('\n'); nl != std::string::npos) {
				line = buffer_.substr(0, nl);
				buffer_.erase(0, nl + 1);
				if (!line.empty() && line.back() == '\r') line.pop_back();
				return true;
			}
			if (buffer_.size() > kMaxLine || stopped_) return false;
			pollfd fds[2] = { { fd_, POLLIN, 0 }, { wake_[0], POLLIN, 0 } };
			const int n = ::poll(fds, wake_[0] >= 0 ? 2 : 1, -1);
			if (n < 0) {
				if (errno == EINTR) continue;
				return false;
			}
			if (stopped_ || (fds[1].revents & POLLIN)) return false;
			char chunk[16384];
			const ssize_t got = ::recv(fd_, chunk, sizeof(chunk), 0);
			if (got < 0 && errno == EINTR) continue;
			if (got <= 0) return false;
			buffer_.append(chunk, static_cast<size_t>(got));
		}
	}

	bool write_line(std::string_view text) override {
		std::lock_guard lock(write_mutex_);
		std::string data(text);
		data += '\n';
		size_t sent = 0;
		while (sent < data.size()) {
#ifdef MSG_NOSIGNAL
			const ssize_t n = ::send(fd_, data.data() + sent, data.size() - sent, MSG_NOSIGNAL);
#else
			const ssize_t n = ::send(fd_, data.data() + sent, data.size() - sent, 0);
#endif
			if (n < 0 && errno == EINTR) continue;
			if (n <= 0) return false;
			sent += static_cast<size_t>(n);
		}
		return true;
	}

	void stop() override {
		if (stopped_.exchange(true)) return;
		if (wake_[1] >= 0) {
			const char c = 'x';
			[[maybe_unused]] const ssize_t n = ::write(wake_[1], &c, 1);
		}
	}

private:
	int fd_ = -1;
	int wake_[2] = { -1, -1 };
	std::atomic<bool> stopped_{ false };
	std::mutex write_mutex_;
	std::string buffer_;
};

bool make_address(const std::string& endpoint, sockaddr_un& address) {
	std::memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	if (endpoint.size() + 1 > sizeof(address.sun_path)) return false;
	std::memcpy(address.sun_path, endpoint.c_str(), endpoint.size() + 1);
	return true;
}

#endif

// one connection's loop: requests in, handler, responses out (whenever the handler answers)
void serve_connection(std::shared_ptr<Connection> connection, Server::Handler handler) {
	std::string line;
	while (connection->read_line(line)) {
		if (line.empty()) continue;
		const auto request = Json::parse(line);
		if (!request || !request->is_object()) {
			connection->write_line(Json::object({ { "id", Json() }, { "error", "not a JSON object" } }).dump());
			continue;
		}
		const Json id = (*request)["id"];
		std::weak_ptr<Connection> weak = connection;
		auto answered = std::make_shared<std::atomic<bool>>(false);
		handler(*request, [weak, id, answered](Json response) {
			if (answered->exchange(true)) return;
			const auto c = weak.lock();
			if (!c) return;
			if (!response.is_object()) response = Json::object({ { "result", std::move(response) } });
			response.set("id", id);
			c->write_line(response.dump());
		});
	}
	connection->stop();
}

} // namespace

struct Server::State {
	std::atomic<bool> stopped{ false };
	std::mutex mutex;
	std::vector<std::weak_ptr<Connection>> connections;
#ifdef _WIN32
	HANDLE stop_event = nullptr;
#else
	int listen_fd = -1;
	int wake[2] = { -1, -1 };
	std::string path;
#endif
	void track(const std::shared_ptr<Connection>& c) {
		std::lock_guard lock(mutex);
		std::erase_if(connections, [](const std::weak_ptr<Connection>& w) { return w.expired(); });
		connections.push_back(c);
	}
};

std::string endpoint_for_pid(long long pid) {
#ifdef _WIN32
	std::string user = "user";
	if (const char* u = std::getenv("USERNAME"); u && *u) user = u;
	for (char& c : user) {
		if (c == '\\' || c == '/' || c == ' ') c = '_';
	}
	return std::format("\\\\.\\pipe\\odin-{}-{}", user, static_cast<unsigned long>(pid));
#else
	const std::string preferred = files::generic(files::config_dir() / "ipc" / std::format("{}.sock", static_cast<long>(pid)));
	sockaddr_un probe{};
	if (preferred.size() + 1 <= sizeof(probe.sun_path)) return preferred;
	// a socket path has ~100 bytes: a long home folder falls back to the temporary folder
	std::error_code error;
	fs::path tmp = fs::temp_directory_path(error);
	if (error || files::generic(tmp).size() > 60) tmp = "/tmp";
	return files::generic(tmp / std::format("odin-{}-{}.sock", static_cast<long>(::getuid()), static_cast<long>(pid)));
#endif
}

std::string endpoint_for_this_process() {
#ifdef _WIN32
	return endpoint_for_pid(static_cast<long long>(GetCurrentProcessId()));
#else
	return endpoint_for_pid(static_cast<long long>(::getpid()));
#endif
}

fs::path current_file() { return files::config_dir() / "ipc" / "current.json"; }

std::string find_endpoint() {
	if (const char* e = brand::env(kEndpointName); e && *e) return e;
	std::string text;
	if (!files::read(current_file(), text)) return {};
	const auto v = Json::parse(text);
	return v && v->is_object() ? (*v)["endpoint"].as_string() : std::string();
}

std::unique_ptr<Connection> Connection::connect(const std::string& endpoint, std::string& error) {
	if (endpoint.empty()) {
		error = "no editor endpoint";
		return nullptr;
	}
#ifdef _WIN32
	const std::wstring name = widen(endpoint);
	for (int attempt = 0; attempt < 3; ++attempt) {
		HANDLE h = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
		if (h != INVALID_HANDLE_VALUE) return std::make_unique<PipeConnection>(h);
		const DWORD e = GetLastError();
		if (e == ERROR_PIPE_BUSY) WaitNamedPipeW(name.c_str(), 2000);
		else if (e == ERROR_FILE_NOT_FOUND && attempt == 0) Sleep(50); // between two instances: once more
		else break;
	}
	error = "the editor is not running (no pipe " + endpoint + ")";
	return nullptr;
#else
	sockaddr_un address{};
	if (!make_address(endpoint, address)) {
		error = "endpoint path too long: " + endpoint;
		return nullptr;
	}
	const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0) {
		error = std::string("socket: ") + std::strerror(errno);
		return nullptr;
	}
	::fcntl(fd, F_SETFD, FD_CLOEXEC);
	if (::connect(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0) {
		error = "the editor is not running (" + endpoint + ": " + std::strerror(errno) + ")";
		::close(fd);
		return nullptr;
	}
	return std::make_unique<SocketConnection>(fd);
#endif
}

Server::~Server() { stop(); }

bool Server::start(const std::string& endpoint, Handler handler, std::string& error) {
	stop();
	auto state = std::make_shared<State>();
	endpoint_ = endpoint;
#ifdef _WIN32
	state->stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	const std::wstring name = widen(endpoint);
	auto make_pipe = [name] {
		return CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
			PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, PIPE_UNLIMITED_INSTANCES, 65536, 65536, 0, nullptr);
	};
	// the first instance exists before start() returns: a client connecting right away finds it
	HANDLE first = make_pipe();
	if (first == INVALID_HANDLE_VALUE) {
		error = std::format("CreateNamedPipe {}: error {}", endpoint, static_cast<unsigned long>(GetLastError()));
		return false;
	}
	std::thread([state, make_pipe, first, handler] {
		HANDLE connect_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
		HANDLE next = first;
		while (!state->stopped) {
			HANDLE pipe = next != INVALID_HANDLE_VALUE ? next : make_pipe();
			next = INVALID_HANDLE_VALUE;
			if (pipe == INVALID_HANDLE_VALUE) break;
			OVERLAPPED ov{};
			ov.hEvent = connect_event;
			ResetEvent(connect_event);
			bool connected = ConnectNamedPipe(pipe, &ov) != 0;
			if (!connected) {
				const DWORD e = GetLastError();
				if (e == ERROR_PIPE_CONNECTED) connected = true;
				else if (e == ERROR_IO_PENDING) {
					const HANDLE waits[2] = { connect_event, state->stop_event };
					if (WaitForMultipleObjects(2, waits, FALSE, INFINITE) == WAIT_OBJECT_0) {
						DWORD ignored = 0;
						connected = GetOverlappedResult(pipe, &ov, &ignored, FALSE) != 0;
					} else {
						CancelIoEx(pipe, &ov);
					}
				}
			}
			if (!connected || state->stopped) {
				CloseHandle(pipe);
				continue;
			}
			next = make_pipe(); // listening again before this one is served
			auto connection = std::shared_ptr<Connection>(new PipeConnection(pipe));
			state->track(connection);
			std::thread(serve_connection, connection, handler).detach();
		}
		if (next != INVALID_HANDLE_VALUE) CloseHandle(next);
		CloseHandle(connect_event);
	}).detach();
#else
	sockaddr_un address{};
	if (!make_address(endpoint, address)) {
		error = "endpoint path too long: " + endpoint;
		return false;
	}
	std::error_code ec;
	fs::create_directories(fs::path(endpoint).parent_path(), ec);
	::unlink(endpoint.c_str()); // left by an instance that crashed
	state->listen_fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
	if (state->listen_fd < 0 || ::pipe(state->wake) != 0) {
		error = std::string("socket: ") + std::strerror(errno);
		return false;
	}
	::fcntl(state->listen_fd, F_SETFD, FD_CLOEXEC);
	::fcntl(state->wake[0], F_SETFD, FD_CLOEXEC);
	::fcntl(state->wake[1], F_SETFD, FD_CLOEXEC);
	if (::bind(state->listen_fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0 || ::listen(state->listen_fd, 8) != 0) {
		error = std::string("bind ") + endpoint + ": " + std::strerror(errno);
		::close(state->listen_fd);
		state->listen_fd = -1;
		return false;
	}
	::chmod(endpoint.c_str(), 0600); // this user only
	state->path = endpoint;
	std::thread([state, handler] {
		while (!state->stopped) {
			pollfd fds[2] = { { state->listen_fd, POLLIN, 0 }, { state->wake[0], POLLIN, 0 } };
			if (::poll(fds, 2, -1) < 0) {
				if (errno == EINTR) continue;
				break;
			}
			if (state->stopped || (fds[1].revents & POLLIN)) break;
			const int fd = ::accept(state->listen_fd, nullptr, nullptr);
			if (fd < 0) continue;
			::fcntl(fd, F_SETFD, FD_CLOEXEC);
			auto connection = std::shared_ptr<Connection>(new SocketConnection(fd));
			state->track(connection);
			std::thread(serve_connection, connection, handler).detach();
		}
	}).detach();
#endif
	state_ = std::move(state);
	return true;
}

void Server::stop() {
	if (!state_) return;
	auto state = std::move(state_);
	state->stopped = true;
	{
		std::lock_guard lock(state->mutex);
		for (auto& w : state->connections) {
			if (auto c = w.lock()) c->stop();
		}
	}
#ifdef _WIN32
	if (state->stop_event) SetEvent(state->stop_event);
#else
	if (state->wake[1] >= 0) {
		const char c = 'x';
		[[maybe_unused]] const ssize_t n = ::write(state->wake[1], &c, 1);
	}
	if (!state->path.empty()) ::unlink(state->path.c_str());
	// the accept thread owns the descriptors from here: it exits on the wake byte; the
	// descriptors close when the process ends (a stopped server is not restarted)
#endif
}

std::optional<Json> Client::call(const std::string& method, Json params, std::string& error) {
	for (int attempt = 0; attempt < 2; ++attempt) {
		if (!connection_) {
			connection_ = Connection::connect(endpoint_, error);
			if (!connection_) return std::nullopt;
		}
		const long long id = next_id_++;
		Json request = Json::object({ { "id", id }, { "method", method }, { "params", params } });
		if (!connection_->write_line(request.dump())) {
			connection_.reset(); // an editor restarted since: connect again once
			continue;
		}
		std::string line;
		while (connection_->read_line(line)) {
			const auto response = Json::parse(line);
			if (!response || !response->is_object()) continue;
			if ((*response)["id"].as_number(-1) != static_cast<double>(id)) continue; // an event, or an old answer
			if (response->has("error") && !(*response)["error"].is_null()) {
				error = (*response)["error"].is_string() ? (*response)["error"].as_string() : (*response)["error"].dump();
				return std::nullopt;
			}
			return (*response)["result"];
		}
		connection_.reset();
		error = "the editor closed the connection";
		return std::nullopt;
	}
	return std::nullopt;
}

} // namespace ed::ipc
