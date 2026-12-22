// A local channel between the running editor and helper processes (the MCP
// server `odin-editor --mcp` that Claude Code starts): one JSON document per
// line, both ways.
//
//   request   {"id": 7, "method": "open_file", "params": {...}}
//   response  {"id": 7, "result": {...}}   or   {"id": 7, "error": "why"}
//
// Endpoints: a Unix domain socket (<config>/ipc/<pid>.sock, or in the temporary
// folder when that path is too long for a socket) on macOS / Linux, a named pipe
// (\\.\pipe\odin-<user>-<pid>) on Windows. The editor writes the latest
// instance's endpoint to <config>/ipc/current.json for clients started without
// ODIN_IPC (and CUSTOM_EDITOR_IPC) in their environment.
//
// Every connection has a thread of its own that reads requests; the handler may
// answer later and from any thread (a question to the user waits for an answer),
// writes are serialized per connection.
#pragma once

#include "core/json.hpp"

#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace ed::ipc {

namespace fs = std::filesystem;

// ODIN_IPC / ODIN_SESSION; the editor also sets the old CUSTOM_EDITOR_IPC / CUSTOM_EDITOR_SESSION
// (core/brand.hpp) and the clients read them when the new ones are not there
inline constexpr const char* kEndpointName = "IPC";
inline constexpr const char* kSessionName = "SESSION";
inline constexpr const char* kEndpointEnv = "ODIN_IPC";
inline constexpr const char* kSessionEnv = "ODIN_SESSION";
inline constexpr const char* kLegacyEndpointEnv = "CUSTOM_EDITOR_IPC";
inline constexpr const char* kLegacySessionEnv = "CUSTOM_EDITOR_SESSION";
// what a detached child must not inherit (it is no session of this editor)
inline const std::vector<std::string>& session_env_names() {
	static const std::vector<std::string> names = { kEndpointEnv, kSessionEnv, kLegacyEndpointEnv, kLegacySessionEnv };
	return names;
}

// this process's endpoint name
std::string endpoint_for_this_process();
// another Odin process's (its pid: another window, to ask it something)
std::string endpoint_for_pid(long long pid);
// <config>/ipc/current.json
fs::path current_file();

// One open connection: whole lines in, whole lines out (without the '\n').
class Connection {
public:
	virtual ~Connection() = default;
	// blocks until a line, false when the other side closed (or stop())
	virtual bool read_line(std::string& line) = 0;
	// thread-safe
	virtual bool write_line(std::string_view line) = 0;
	// wakes a blocked read_line and closes
	virtual void stop() = 0;

	// client side; nullptr with `error` set when nobody listens there
	static std::unique_ptr<Connection> connect(const std::string& endpoint, std::string& error);
};

// The editor's side: accepts connections, hands every request to the handler.
class Server {
public:
	// reply: send the response (once); callable from any thread, after the connection closed too
	using Reply = std::function<void(Json response)>;
	using Handler = std::function<void(const Json& request, Reply reply)>;

	Server() = default;
	~Server();
	Server(const Server&) = delete;
	Server& operator=(const Server&) = delete;

	bool start(const std::string& endpoint, Handler handler, std::string& error);
	void stop();
	const std::string& endpoint() const { return endpoint_; }

private:
	struct State;
	std::shared_ptr<State> state_;
	std::string endpoint_;
};

// A client that sends requests and waits for their responses (one at a time).
class Client {
public:
	explicit Client(std::string endpoint) : endpoint_(std::move(endpoint)) {}
	// the result, or nullopt with `error` (not running, closed, an error response)
	std::optional<Json> call(const std::string& method, Json params, std::string& error);
	const std::string& endpoint() const { return endpoint_; }

private:
	std::string endpoint_;
	std::unique_ptr<Connection> connection_;
	long long next_id_ = 1;
};

// The endpoint a client should use: ODIN_IPC (or CUSTOM_EDITOR_IPC), else the one in current.json
// (empty when neither is there).
std::string find_endpoint();

} // namespace ed::ipc
