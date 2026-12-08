#include "browser/cdp.hpp"

#include <chrono>
#include <future>
#include <vector>

namespace ed::browser {

std::string CdpDispatcher::request(const std::string& method, Json params, const std::string& session, CdpReply reply, int* id_out) {
	int id = 0;
	{
		std::lock_guard lock(mutex_);
		id = next_id_++;
		if (reply) pending_[id] = std::move(reply);
	}
	if (id_out) *id_out = id;
	Json msg = Json::object({ { "id", id }, { "method", method }, { "params", params.is_object() ? std::move(params) : Json::object() } });
	if (!session.empty()) msg.set("sessionId", session);
	return msg.dump();
}

void CdpDispatcher::handle(std::string_view message) {
	auto parsed = Json::parse(message);
	if (!parsed || !parsed->is_object()) return;
	const Json& msg = *parsed;
	if (msg.has("id") && msg["id"].is_number()) {
		const int id = msg["id"].as_int();
		CdpReply reply;
		{
			std::lock_guard lock(mutex_);
			const auto it = pending_.find(id);
			if (it == pending_.end()) return;
			reply = std::move(it->second);
			pending_.erase(it);
		}
		if (!reply) return;
		if (msg.has("error")) {
			std::string error = msg["error"]["message"].as_string();
			if (error.empty()) error = msg["error"].dump();
			reply(Json::object(), error);
		} else {
			reply(msg["result"], {});
		}
		return;
	}
	if (!msg["method"].is_string()) return;
	std::shared_ptr<CdpEvent> events;
	{
		std::lock_guard lock(mutex_);
		events = events_;
	}
	if (events && *events) (*events)(msg["method"].as_string(), msg["params"], msg["sessionId"].as_string());
}

void CdpDispatcher::fail_all(const std::string& error) {
	std::map<int, CdpReply> pending;
	{
		std::lock_guard lock(mutex_);
		pending.swap(pending_);
	}
	for (auto& [id, reply] : pending)
		if (reply) reply(Json::object(), error);
}

void CdpDispatcher::set_event_handler(CdpEvent handler) {
	std::lock_guard lock(mutex_);
	events_ = std::make_shared<CdpEvent>(std::move(handler));
}

size_t CdpDispatcher::pending() const {
	std::lock_guard lock(mutex_);
	return pending_.size();
}

CdpClient::CdpClient() = default;

CdpClient::~CdpClient() { close(); }

bool CdpClient::connect(const std::string& ws_url, std::string& error) {
	close();
	{
		std::lock_guard lock(closed_->mutex);
		closed_->off = false;
	}
	auto socket = std::make_shared<ws::WebSocket>();
	// the reader thread holds what it calls, never the client (which may go from its callbacks)
	socket->on_message = [dispatcher = dispatcher_](std::string message) { dispatcher->handle(message); };
	socket->on_closed = [dispatcher = dispatcher_, closed = closed_] {
		dispatcher->fail_all("the browser closed the connection");
		std::function<void()> handler;
		{
			std::lock_guard lock(closed->mutex);
			if (!closed->off) handler = closed->handler;
		}
		if (handler) handler();
	};
	if (!socket->connect(ws_url, error)) return false;
	std::lock_guard lock(mutex_);
	socket_ = std::move(socket);
	return true;
}

bool CdpClient::connected() const {
	std::lock_guard lock(mutex_);
	return socket_ && socket_->is_open();
}

void CdpClient::close() {
	std::shared_ptr<ws::WebSocket> socket;
	{
		std::lock_guard lock(mutex_);
		socket = std::move(socket_);
		socket_.reset();
	}
	{
		std::lock_guard lock(closed_->mutex);
		closed_->off = true;
	}
	if (socket) {
		socket->silence(); // no event after this (one under way on the reader thread ends)
		socket->close();   // joined (unless this is the reader's callback: it ends by itself)
	}
	dispatcher_->fail_all("closed");
}

void CdpClient::on_closed(std::function<void()> handler) {
	std::lock_guard lock(closed_->mutex);
	closed_->handler = std::move(handler);
}

void CdpClient::send(const std::string& method, Json params, CdpReply reply, const std::string& session) {
	int id = 0;
	const std::string line = dispatcher_->request(method, std::move(params), session, reply, &id);
	std::shared_ptr<ws::WebSocket> socket;
	{
		std::lock_guard lock(mutex_);
		socket = socket_;
	}
	if (!socket || !socket->send_text(line)) {
		// never sent: its reply says so (the dispatcher forgets it by answering it)
		dispatcher_->handle(Json::object({ { "id", id }, { "error", Json::object({ { "message", "not connected to the browser" } }) } }).dump());
	}
}

std::optional<Json> CdpClient::call(const std::string& method, Json params, std::string& error, const std::string& session, int timeout_ms) {
	auto promise = std::make_shared<std::promise<std::pair<Json, std::string>>>();
	auto future = promise->get_future();
	send(method, std::move(params), [promise](const Json& result, const std::string& e) { promise->set_value({ result, e }); }, session);
	if (future.wait_for(std::chrono::milliseconds(timeout_ms)) != std::future_status::ready) {
		error = method + ": no answer from the browser";
		return std::nullopt;
	}
	auto [result, e] = future.get();
	if (!e.empty()) {
		error = method + ": " + e;
		return std::nullopt;
	}
	return result;
}

} // namespace ed::browser
