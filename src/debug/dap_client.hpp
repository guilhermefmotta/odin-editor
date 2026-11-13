// A Debug Adapter Protocol connection: the adapter as a child process (stdio)
// or a TCP socket. Messages are framed with Content-Length; requests carry a
// seq and their responses come back by request_seq to the callback given.
//
// Threads: a reader thread splits frames; every callback runs on the UI thread
// (post_ui). Requests are sent from the UI thread.
#pragma once

#include "core/json.hpp"

#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace ed::dap {

namespace fs = std::filesystem;

class Transport; // process or socket

class DapClient : public std::enable_shared_from_this<DapClient> {
public:
	using ResponseFn = std::function<void(bool success, const Json& body, const std::string& message)>;
	using EventFn = std::function<void(const std::string& event, const Json& body)>;
	using ExitFn = std::function<void(const std::string& reason)>;

	DapClient(EventFn on_event, ExitFn on_exit);
	~DapClient();
	DapClient(const DapClient&) = delete;
	DapClient& operator=(const DapClient&) = delete;

	// the adapter as a child process speaking on stdin / stdout
	bool start_process(const std::vector<std::string>& command, const fs::path& cwd);
	// an adapter already listening (debugpy --listen, codelldb --port, a remote target)
	bool connect_tcp(const std::string& host, int port, std::string& error);

	void request(const std::string& command, Json arguments, ResponseFn on_response = {});
	// stops the transport; pending callbacks are dropped
	void close();
	bool connected() const;

private:
	struct Inbox; // shared with the reader thread
	void deliver(const std::string& body);
	void respond(int request_seq, const std::string& command, bool success);

	std::shared_ptr<Inbox> inbox_;
	std::unique_ptr<Transport> transport_;
	std::unordered_map<int, std::pair<std::string, ResponseFn>> pending_;
	EventFn on_event_;
	ExitFn on_exit_;
	int seq_ = 1;
};

} // namespace ed::dap
