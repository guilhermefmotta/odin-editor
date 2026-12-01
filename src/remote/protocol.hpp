// The remote server's wire format (docs/remote.md, "Wire protocol"): length-prefixed frames,
// each a JSON header and a raw body, on the transport's stdio. Pure code (no Raven, no I/O):
// the editor's Channel, the server and the unit tests share it.
//
//   u32 BE  L: the bytes after this field (L <= kMaxFrame)
//   u32 BE  H: the header's bytes (H <= L - 4)
//   H bytes JSON header, then L - 4 - H bytes of body
#pragma once

#include "core/json.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace ed::remote {

// 2: proc/exec output in progress bodies, proc/stderr, ipc/call (phase 2)
// 3: net/connect, net/write, net/close, net/ports (port forwarding, phase 3)
// 4: ping, persistent terminals (proc/spawn persist, proc/attach, proc/sessions), daemon/* (the
//    routines service on the host), initialize's persist / keep_minutes / exe_size (phase 4)
constexpr int kProtocolVersion = 4;
constexpr uint32_t kMaxFrame = 16u << 20;      // a frame, header and body
constexpr size_t kFileChunk = 1u << 20;         // fs/read and fs/write ranges
constexpr size_t kStreamChunk = 64u << 10;      // process output per frame
constexpr size_t kStreamWindow = 1u << 20;      // unacknowledged output a stream may have in flight
constexpr size_t kExecChunk = 1u << 20;        // proc/exec output per progress frame

// lines the bootstrap script and the server print before the frames start
constexpr std::string_view kServerMarker = "#CUSTOM-EDITOR-REMOTE-SERVER";
constexpr std::string_view kInstallMarker = "#CUSTOM-EDITOR-NEED-INSTALL";
constexpr std::string_view kInstallFailedMarker = "#CUSTOM-EDITOR-INSTALL-FAILED";

// the version of this build (git describe at configure time), what the server folder is named after
const char* version();

struct Error {
	std::string code;    // ENOENT, EEXIST, CONFLICT, CANCELLED, DISCONNECTED, TIMEOUT...
	std::string message;
};
Json error_json(const Error& error);
Error error_from(const Json& json);

struct Frame {
	Json header;
	std::string body;
};

// one frame, ready to write
std::string encode(const Json& header, std::string_view body = {});

// Frames out of a byte stream cut anywhere: feed() what was read, next() the complete frames.
class FrameDecoder {
public:
	void feed(std::string_view bytes);
	// the next complete frame; nullopt when more bytes are needed (or the stream is broken: failed())
	std::optional<Frame> next();
	bool failed() const { return !error_.empty(); }
	const std::string& error() const { return error_; }
	size_t buffered() const { return buffer_.size() - pos_; }

private:
	std::string buffer_;
	size_t pos_ = 0;
	std::string error_;
};

// big-endian u32 helpers (exposed for the tests)
void put_u32(std::string& out, uint32_t value);
uint32_t get_u32(const char* p);

} // namespace ed::remote
