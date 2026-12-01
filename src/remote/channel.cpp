#include "remote/channel.hpp"

#include <memory>

namespace ed::remote {

uint64_t Channel::request(const std::string& method, Json params, std::string body, Done done, Progress progress) {
	if (closed_) {
		Error why;
		{
			std::lock_guard lock(mutex_);
			why = close_reason_.code.empty() ? Error{ "DISCONNECTED", "not connected" } : close_reason_;
		}
		if (done) done({ {}, {}, why });
		return 0;
	}
	const uint64_t id = ++next_id_;
	{
		std::unique_lock lock(mutex_);
		if (closed_) { // closed in between: close() already failed what was pending
			const Error why = close_reason_;
			lock.unlock();
			if (done) done({ {}, {}, why });
			return 0;
		}
		pending_[id] = { std::move(done), std::move(progress) };
	}
	const bool sent = writer_(encode(Json::object({ { "id", static_cast<double>(id) }, { "method", method }, { "params", std::move(params) } }), body));
	if (!sent) {
		Done d;
		{
			std::lock_guard lock(mutex_);
			if (auto it = pending_.find(id); it != pending_.end()) {
				d = std::move(it->second.done);
				pending_.erase(it);
			}
		}
		if (d) d({ {}, {}, Error{ "DISCONNECTED", "the connection is closed" } });
	}
	return id;
}

Reply Channel::call(const std::string& method, Json params, std::string body, std::chrono::milliseconds timeout) {
	struct Wait {
		std::mutex m;
		std::condition_variable cv;
		std::optional<Reply> reply;
	};
	auto wait = std::make_shared<Wait>();
	const uint64_t id = request(method, std::move(params), std::move(body), [wait](Reply r) {
		{
			std::lock_guard lock(wait->m);
			wait->reply = std::move(r);
		}
		wait->cv.notify_all();
	});
	std::unique_lock lock(wait->m);
	if (!wait->cv.wait_for(lock, timeout, [&] { return wait->reply.has_value(); })) {
		lock.unlock();
		cancel(id);
		lock.lock();
		wait->cv.wait(lock, [&] { return wait->reply.has_value(); });
		wait->reply->error = Error{ "TIMEOUT", method + " timed out" };
	}
	return std::move(*wait->reply);
}

void Channel::cancel(uint64_t id) {
	Done done;
	{
		std::lock_guard lock(mutex_);
		auto it = pending_.find(id);
		if (it == pending_.end()) return;
		done = std::move(it->second.done);
		pending_.erase(it);
	}
	if (!closed_) writer_(encode(Json::object({ { "method", "$/cancel" }, { "params", Json::object({ { "id", static_cast<double>(id) } }) } })));
	if (done) done({ {}, {}, Error{ "CANCELLED", "cancelled" } });
}

bool Channel::notify(const std::string& method, Json params, std::string_view body) {
	if (closed_) return false;
	return writer_(encode(Json::object({ { "method", method }, { "params", std::move(params) } }), body));
}

void Channel::set_stream(uint64_t stream, StreamFn fn) {
	std::string early;
	bool eof = false;
	{
		std::lock_guard lock(mutex_);
		if (auto it = early_.find(stream); it != early_.end()) {
			early = std::move(it->second);
			early_.erase(it);
		}
		if (auto it = early_eof_.find(stream); it != early_eof_.end()) {
			eof = it->second;
			early_eof_.erase(it);
		}
		if (!eof) streams_[stream] = fn;
	}
	if (!early.empty()) fn(early, false);
	if (eof) fn({}, true);
}

void Channel::drop_stream(uint64_t stream) {
	std::lock_guard lock(mutex_);
	streams_.erase(stream);
	early_.erase(stream);
	early_eof_.erase(stream);
}

void Channel::on_notification(NotifyFn fn) {
	std::lock_guard lock(mutex_);
	on_notification_ = std::move(fn);
}

size_t Channel::pending() const {
	std::lock_guard lock(mutex_);
	return pending_.size();
}

void Channel::feed(std::string_view bytes) {
	decoder_.feed(bytes);
	while (std::optional<Frame> frame = decoder_.next()) dispatch(std::move(*frame));
	if (decoder_.failed()) close({ "EIO", "protocol error: " + decoder_.error() });
}

void Channel::dispatch(Frame&& frame) {
	const Json& h = frame.header;
	// stream data
	if (h.has("stream") && !h.has("method")) {
		const uint64_t sid = static_cast<uint64_t>(h["stream"].as_number());
		const bool eof = h["eof"].as_bool();
		StreamFn fn;
		{
			std::lock_guard lock(mutex_);
			auto it = streams_.find(sid);
			if (it == streams_.end()) {
				// not registered yet (the spawn's answer is being handled): kept for set_stream
				early_[sid] += frame.body;
				if (eof) early_eof_[sid] = true;
				return;
			}
			fn = it->second;
			if (eof) streams_.erase(it);
		}
		if (!frame.body.empty()) fn(frame.body, false);
		if (eof) fn({}, true);
		return;
	}
	// a response
	if (h.has("id") && !h.has("method")) {
		const uint64_t id = static_cast<uint64_t>(h["id"].as_number());
		Done done;
		{
			std::lock_guard lock(mutex_);
			auto it = pending_.find(id);
			if (it == pending_.end()) return; // cancelled, or timed out
			done = std::move(it->second.done);
			pending_.erase(it);
		}
		Reply reply;
		if (h.has("error")) reply.error = error_from(h["error"]);
		else reply.result = h["result"];
		reply.body = std::move(frame.body);
		if (done) done(std::move(reply));
		return;
	}
	// a notification: a request's progress, or for whoever listens
	const std::string& method = h["method"].as_string();
	const Json& params = h["params"];
	if (params.has("request")) {
		Progress progress;
		{
			std::lock_guard lock(mutex_);
			auto it = pending_.find(static_cast<uint64_t>(params["request"].as_number()));
			if (it == pending_.end()) return;
			progress = it->second.progress;
		}
		if (progress) progress(params, frame.body);
		return;
	}
	NotifyFn fn;
	{
		std::lock_guard lock(mutex_);
		fn = on_notification_;
	}
	if (fn) fn(method, params, frame.body);
}

void Channel::close(const Error& why) {
	if (closed_.exchange(true)) return;
	std::unordered_map<uint64_t, Pending> pending;
	std::unordered_map<uint64_t, StreamFn> streams;
	{
		std::lock_guard lock(mutex_);
		close_reason_ = why;
		pending.swap(pending_);
		streams.swap(streams_);
	}
	for (auto& [id, p] : pending)
		if (p.done) p.done({ {}, {}, why });
	for (auto& [sid, fn] : streams)
		if (fn) fn({}, true);
}

} // namespace ed::remote
