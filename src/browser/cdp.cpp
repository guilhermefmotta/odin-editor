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

CdpClient::CdpClient() : closed_(std::make_shared<std::function<void()>>()) {}

CdpClient::~CdpClient() { close(); }

bool CdpClient::connect(const std::string& ws_url, std::string& error) {
	close();
	socket_ = std::make_unique<ws::WebSocket>();
	socket_->on_message = [this](std::string message) { dispatcher_.handle(message); };
	auto closed = closed_;
	socket_->on_closed = [this, closed] {
		dispatcher_.fail_all("the browser closed the connection");
		if (*closed) (*closed)();
	};
	if (!socket_->connect(ws_url, error)) {
		socket_.reset();
		return false;
	}
	return true;
}

void CdpClient::close() {
	if (!socket_) return;
	socket_->on_closed = nullptr;
	socket_->close();
	socket_.reset();
	dispatcher_.fail_all("closed");
}

void CdpClient::on_closed(std::function<void()> handler) { *closed_ = std::move(handler); }

void CdpClient::send(const std::string& method, Json params, CdpReply reply, const std::string& session) {
	int id = 0;
	const std::string line = dispatcher_.request(method, std::move(params), session, reply, &id);
	if (!socket_ || !socket_->send_text(line)) {
		// never sent: its reply says so (the dispatcher forgets it by answering it)
		dispatcher_.handle(Json::object({ { "id", id }, { "error", Json::object({ { "message", "not connected to the browser" } }) } }).dump());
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
