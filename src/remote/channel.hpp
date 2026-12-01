// The client side of the protocol (docs/remote.md): requests with ids and their answers,
// notifications, progress of long requests, streams, cancellation. It knows nothing of the
// transport: frames go out through a writer function, bytes come in through feed() (from the
// transport's reader thread). Callbacks run on the thread that fed the bytes, or the caller's
// for a request that fails at once (closed channel): never under the channel's lock.
#pragma once

#include "remote/protocol.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

namespace ed::remote {

struct Reply {
	Json result;
	std::string body;
	std::optional<Error> error;
	bool ok() const { return !error.has_value(); }
};

class Channel {
public:
	using Writer = std::function<bool(std::string frame)>;
	using Done = std::function<void(Reply)>;
	using Progress = std::function<void(const Json& params, std::string_view body)>; // body: a chunk of output (proc/exec)
	using StreamFn = std::function<void(std::string_view data, bool eof)>;
	using NotifyFn = std::function<void(const std::string& method, const Json& params, std::string_view body)>;

	explicit Channel(Writer writer) : writer_(std::move(writer)) {}
	Channel(const Channel&) = delete;
	Channel& operator=(const Channel&) = delete;

	// a request; `done` runs once (answer, error, cancel, or the channel closing). Returns its id
	// (0: the channel is closed and done already ran with DISCONNECTED).
	uint64_t request(const std::string& method, Json params, std::string body, Done done, Progress progress = {});
	// blocking: for worker threads only (never the UI thread)
	Reply call(const std::string& method, Json params, std::string body = {},
		std::chrono::milliseconds timeout = std::chrono::milliseconds(30000));
	// asks the server to stop a request; its done runs now with CANCELLED (a late answer is dropped)
	void cancel(uint64_t id);
	bool notify(const std::string& method, Json params, std::string_view body = {});

	// the bytes of a stream (process output); data that came before it was registered is replayed
	void set_stream(uint64_t stream, StreamFn fn);
	void drop_stream(uint64_t stream);
	// notifications that are not a request's progress (fs/changed, proc/exit)
	void on_notification(NotifyFn fn);

	// bytes from the transport, cut anywhere
	void feed(std::string_view bytes);
	// the transport is gone: every pending request fails with `why`, new ones fail at once
	void close(const Error& why);
	bool closed() const { return closed_; }
	size_t pending() const;
	// the frame stream was corrupt (feed() closes the channel then)
	bool corrupt() const { return decoder_.failed(); }

private:
	struct Pending {
		Done done;
		Progress progress;
	};
	void dispatch(Frame&& frame);

	Writer writer_;
	FrameDecoder decoder_; // used by the feeding thread only
	mutable std::mutex mutex_;
	std::unordered_map<uint64_t, Pending> pending_;
	std::unordered_map<uint64_t, StreamFn> streams_;
	std::unordered_map<uint64_t, std::string> early_; // stream bytes before set_stream (eof: a trailing \0 marker kept apart)
	std::map<uint64_t, bool> early_eof_;
	NotifyFn on_notification_;
	std::atomic<uint64_t> next_id_{ 0 };
	std::atomic<bool> closed_{ false };
	Error close_reason_;
};

} // namespace ed::remote
