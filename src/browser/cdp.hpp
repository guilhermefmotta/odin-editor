// The Chrome DevTools Protocol over one WebSocket (the browser's endpoint): JSON-RPC requests with
// ids, their replies, and events, each possibly of a page's session (Target.attachToTarget with
// flatten: true multiplexes the pages on the browser's socket through "sessionId").
//
// CdpDispatcher is the pure part (ids, pending replies, events: tested without a socket);
// CdpClient puts it on a ws::WebSocket. Replies and events run on the socket's reader thread.
#pragma once

#include "browser/websocket.hpp"
#include "core/json.hpp"

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace ed::browser {

// result (an object) or an error message (empty on success)
using CdpReply = std::function<void(const Json& result, const std::string& error)>;
// method, params, session ("" for the browser's own events)
using CdpEvent = std::function<void(const std::string& method, const Json& params, const std::string& session)>;

class CdpDispatcher {
public:
	// the line to send for a request; its reply goes to `reply` (may be empty)
	std::string request(const std::string& method, Json params, const std::string& session, CdpReply reply, int* id_out = nullptr);
	// a message from the browser: a reply (by id) or an event
	void handle(std::string_view message);
	// every pending reply gets `error` (the socket closed)
	void fail_all(const std::string& error);
	void set_event_handler(CdpEvent handler);
	size_t pending() const;

private:
	mutable std::mutex mutex_;
	int next_id_ = 1;
	std::map<int, CdpReply> pending_;
	std::shared_ptr<CdpEvent> events_;
};

class CdpClient {
public:
	CdpClient();
	~CdpClient();
	CdpClient(const CdpClient&) = delete;
	CdpClient& operator=(const CdpClient&) = delete;

	// blocks for the handshake (off the UI thread)
	bool connect(const std::string& ws_url, std::string& error);
	void close();
	bool connected() const { return socket_ && socket_->is_open(); }

	void send(const std::string& method, Json params = Json::object(), CdpReply reply = {}, const std::string& session = {});
	// blocks until the reply (never on the reader thread: a reply's callback must not call it)
	std::optional<Json> call(const std::string& method, Json params, std::string& error, const std::string& session = {}, int timeout_ms = 15000);

	void on_event(CdpEvent handler) { dispatcher_.set_event_handler(std::move(handler)); }
	void on_closed(std::function<void()> handler);

private:
	CdpDispatcher dispatcher_;
	std::unique_ptr<ws::WebSocket> socket_;
	std::shared_ptr<std::function<void()>> closed_;
};

} // namespace ed::browser
