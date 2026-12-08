// A minimal WebSocket client (RFC 6455) for the Chrome DevTools Protocol: ws:// only (DevTools
// listens on 127.0.0.1), text and binary messages, fragmentation, ping / pong, close. The framing
// is pure (encode_frame, FrameParser, the handshake) so it is tested without a socket; WebSocket
// puts it on a TCP socket of remote/net with a reader thread.
#pragma once

#include "remote/net.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

namespace ed::ws {

enum class Opcode : uint8_t { Continuation = 0x0, Text = 0x1, Binary = 0x2, Close = 0x8, Ping = 0x9, Pong = 0xA };

// one frame on the wire; a client masks every frame it sends (`mask_key` is the 4 bytes used)
std::string encode_frame(Opcode opcode, std::string_view payload, bool mask, uint32_t mask_key, bool fin = true);

// Bytes in, messages out: a text / binary message once its last fragment came; control frames
// (ping, pong, close) as they come, between fragments too.
class FrameParser {
public:
	struct Message {
		Opcode opcode = Opcode::Text;
		std::string payload;
	};
	explicit FrameParser(size_t max_message = 256u * 1024u * 1024u) : max_message_(max_message) {}
	void feed(std::string_view bytes) { buffer_.append(bytes); }
	// the next complete message / control frame; false when more bytes are needed (or failed())
	bool next(Message& out);
	// a protocol error (a frame too large, a continuation without a start, a bad opcode)
	bool failed() const { return failed_; }
	const std::string& error() const { return error_; }

private:
	std::string buffer_;
	size_t offset_ = 0;
	std::string partial_;
	Opcode partial_opcode_ = Opcode::Text;
	bool in_message_ = false;
	bool failed_ = false;
	std::string error_;
	size_t max_message_;
	void fail(std::string error) {
		failed_ = true;
		error_ = std::move(error);
	}
};

// ws://host:port/path
struct Url {
	std::string host;
	int port = 80;
	std::string path = "/";
};
std::optional<Url> parse_url(std::string_view url);

// the 20 bytes of SHA-1 (the handshake's accept key needs it)
std::string sha1(std::string_view data);
// base64(SHA-1(key + the RFC's GUID)): what the server must answer in Sec-WebSocket-Accept
std::string accept_key(std::string_view key);
std::string handshake_request(const Url& url, std::string_view key);
// a 101 answer whose Sec-WebSocket-Accept matches `key`; `error` says what is wrong otherwise
bool check_handshake(std::string_view response_head, std::string_view key, std::string& error);

// A connection: connect() blocks until the handshake is done (call it off the UI thread);
// messages arrive on the reader thread through on_message.
//
// The reader thread owns a share of the connection (the socket, the callbacks): the WebSocket may
// be closed or destroyed from any thread, its own reader's callbacks included (it then lets the
// reader end by itself). The socket is shut down first (that wakes a blocked recv, WinSock too)
// and closed only once the reader is done with it.
class WebSocket {
public:
	WebSocket() = default;
	~WebSocket();
	WebSocket(const WebSocket&) = delete;
	WebSocket& operator=(const WebSocket&) = delete;

	// set before connect()
	std::function<void(std::string message)> on_message;
	std::function<void()> on_closed; // once, on the reader thread (the peer went away, or close())

	bool connect(const std::string& url, std::string& error);
	bool send_text(std::string_view text);
	// a close frame, then the socket; joins the reader (unless called from it)
	void close();
	// no callback any more (what is under way ends): before letting go of what they use
	void silence();
	bool is_open() const;

private:
	struct Conn;
	static void read_loop(const std::shared_ptr<Conn>& conn, std::string leftover);
	std::shared_ptr<Conn> conn_;
	std::thread reader_;
	mutable std::mutex mutex_; // conn_ / reader_
};

} // namespace ed::ws
