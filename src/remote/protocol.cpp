#include "remote/protocol.hpp"

#ifndef EDITOR_VERSION
#define EDITOR_VERSION "dev"
#endif

namespace ed::remote {

const char* version() { return EDITOR_VERSION; }

Json error_json(const Error& error) {
	return Json::object({ { "code", error.code }, { "message", error.message } });
}

Error error_from(const Json& json) {
	Error e{ json["code"].as_string_or("EIO"), json["message"].as_string() };
	if (e.message.empty()) e.message = e.code;
	return e;
}

void put_u32(std::string& out, uint32_t value) {
	out += static_cast<char>((value >> 24) & 0xFF);
	out += static_cast<char>((value >> 16) & 0xFF);
	out += static_cast<char>((value >> 8) & 0xFF);
	out += static_cast<char>(value & 0xFF);
}

uint32_t get_u32(const char* p) {
	const auto* u = reinterpret_cast<const unsigned char*>(p);
	return (static_cast<uint32_t>(u[0]) << 24) | (static_cast<uint32_t>(u[1]) << 16) | (static_cast<uint32_t>(u[2]) << 8) | u[3];
}

std::string encode(const Json& header, std::string_view body) {
	const std::string head = header.dump();
	std::string out;
	out.reserve(8 + head.size() + body.size());
	put_u32(out, static_cast<uint32_t>(4 + head.size() + body.size()));
	put_u32(out, static_cast<uint32_t>(head.size()));
	out += head;
	out.append(body.data(), body.size());
	return out;
}

void FrameDecoder::feed(std::string_view bytes) {
	if (failed()) return;
	// drop what was consumed before growing (keeps the buffer at about one frame)
	if (pos_ > 0 && pos_ >= buffer_.size() / 2) {
		buffer_.erase(0, pos_);
		pos_ = 0;
	}
	buffer_.append(bytes.data(), bytes.size());
}

std::optional<Frame> FrameDecoder::next() {
	if (failed()) return std::nullopt;
	const size_t available = buffer_.size() - pos_;
	if (available < 4) return std::nullopt;
	const uint32_t length = get_u32(buffer_.data() + pos_);
	if (length < 4 || length > kMaxFrame) {
		error_ = "bad frame length " + std::to_string(length);
		return std::nullopt;
	}
	if (available < 4u + length) return std::nullopt;
	const uint32_t head = get_u32(buffer_.data() + pos_ + 4);
	if (head > length - 4) {
		error_ = "bad header length " + std::to_string(head);
		return std::nullopt;
	}
	const char* start = buffer_.data() + pos_ + 8;
	std::optional<Json> header = Json::parse(std::string_view(start, head));
	if (!header || !header->is_object()) {
		error_ = "header is not a JSON object";
		return std::nullopt;
	}
	Frame frame{ std::move(*header), std::string(start + head, length - 4 - head) };
	pos_ += 4u + length;
	if (pos_ == buffer_.size()) {
		buffer_.clear();
		pos_ = 0;
	}
	return frame;
}

} // namespace ed::remote
