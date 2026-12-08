#include "account/crypto.hpp"

extern "C" {
#include "monocypher-ed25519.h"
}

#include <cstring>

#if defined(_WIN32)
#include <windows.h>
#include <bcrypt.h>
#elif defined(__APPLE__)
#include <stdlib.h> // arc4random_buf
#else
#include <cerrno>
#include <sys/random.h>
#endif

namespace ed::account {

namespace {

constexpr uint32_t kK[64] = {
	0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be,
	0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa,
	0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85,
	0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
	0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f,
	0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2 };

inline uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

void block(uint32_t h[8], const uint8_t* p) {
	uint32_t w[64];
	for (int i = 0; i < 16; ++i)
		w[i] = (uint32_t(p[i * 4]) << 24) | (uint32_t(p[i * 4 + 1]) << 16) | (uint32_t(p[i * 4 + 2]) << 8) | uint32_t(p[i * 4 + 3]);
	for (int i = 16; i < 64; ++i) {
		const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
		const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
		w[i] = w[i - 16] + s0 + w[i - 7] + s1;
	}
	uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], k = h[7];
	for (int i = 0; i < 64; ++i) {
		const uint32_t t1 = k + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + kK[i] + w[i];
		const uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
		k = g;
		g = f;
		f = e;
		e = d + t1;
		d = c;
		c = b;
		b = a;
		a = t1 + t2;
	}
	h[0] += a;
	h[1] += b;
	h[2] += c;
	h[3] += d;
	h[4] += e;
	h[5] += f;
	h[6] += g;
	h[7] += k;
}

constexpr char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
constexpr char kB64Url[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

std::string encode(std::string_view bytes, const char* alphabet, bool pad) {
	std::string out;
	out.reserve((bytes.size() + 2) / 3 * 4);
	size_t i = 0;
	for (; i + 2 < bytes.size(); i += 3) {
		const uint32_t v = (uint8_t(bytes[i]) << 16) | (uint8_t(bytes[i + 1]) << 8) | uint8_t(bytes[i + 2]);
		out += alphabet[(v >> 18) & 63];
		out += alphabet[(v >> 12) & 63];
		out += alphabet[(v >> 6) & 63];
		out += alphabet[v & 63];
	}
	if (const size_t rest = bytes.size() - i; rest > 0) {
		uint32_t v = uint8_t(bytes[i]) << 16;
		if (rest == 2) v |= uint8_t(bytes[i + 1]) << 8;
		out += alphabet[(v >> 18) & 63];
		out += alphabet[(v >> 12) & 63];
		if (rest == 2) out += alphabet[(v >> 6) & 63];
		if (pad) out += rest == 2 ? "=" : "==";
	}
	return out;
}

int b64_value(char c) {
	if (c >= 'A' && c <= 'Z') return c - 'A';
	if (c >= 'a' && c <= 'z') return c - 'a' + 26;
	if (c >= '0' && c <= '9') return c - '0' + 52;
	if (c == '+' || c == '-') return 62;
	if (c == '/' || c == '_') return 63;
	return -1;
}

} // namespace

std::array<uint8_t, 32> sha256(std::string_view data) {
	uint32_t h[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
	const auto* p = reinterpret_cast<const uint8_t*>(data.data());
	size_t n = data.size();
	while (n >= 64) {
		block(h, p);
		p += 64;
		n -= 64;
	}
	uint8_t tail[128] = {};
	std::memcpy(tail, p, n);
	tail[n] = 0x80;
	const size_t blocks = n + 9 > 64 ? 2 : 1;
	const uint64_t bits = uint64_t(data.size()) * 8;
	for (int i = 0; i < 8; ++i) tail[blocks * 64 - 1 - i] = uint8_t(bits >> (8 * i));
	for (size_t b = 0; b < blocks; ++b) block(h, tail + b * 64);
	std::array<uint8_t, 32> out{};
	for (int i = 0; i < 8; ++i) {
		out[i * 4] = uint8_t(h[i] >> 24);
		out[i * 4 + 1] = uint8_t(h[i] >> 16);
		out[i * 4 + 2] = uint8_t(h[i] >> 8);
		out[i * 4 + 3] = uint8_t(h[i]);
	}
	return out;
}

std::string to_hex(std::string_view bytes) {
	static constexpr char digits[] = "0123456789abcdef";
	std::string out;
	out.reserve(bytes.size() * 2);
	for (unsigned char c : bytes) {
		out += digits[c >> 4];
		out += digits[c & 15];
	}
	return out;
}

std::string sha256_hex(std::string_view data) {
	const auto h = sha256(data);
	return to_hex(std::string_view(reinterpret_cast<const char*>(h.data()), h.size()));
}

std::string base64_encode(std::string_view bytes) { return encode(bytes, kB64, true); }
std::string base64url_encode(std::string_view bytes) { return encode(bytes, kB64Url, false); }

std::optional<std::string> base64_decode(std::string_view text) {
	while (!text.empty() && text.back() == '=') text.remove_suffix(1);
	if (text.size() % 4 == 1) return std::nullopt;
	std::string out;
	out.reserve(text.size() * 3 / 4);
	uint32_t acc = 0;
	int bits = 0;
	for (char c : text) {
		const int v = b64_value(c);
		if (v < 0) return std::nullopt;
		acc = (acc << 6) | uint32_t(v);
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			out += char((acc >> bits) & 0xff);
		}
	}
	// the leftover bits of the last character must be zero (one spelling per value)
	if (bits > 0 && (acc & ((1u << bits) - 1)) != 0) return std::nullopt;
	return out;
}

bool random_bytes(void* out, size_t count) {
	if (count == 0) return true;
#if defined(_WIN32)
	return BCryptGenRandom(nullptr, static_cast<PUCHAR>(out), static_cast<ULONG>(count), BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
#elif defined(__APPLE__)
	arc4random_buf(out, count);
	return true;
#else
	auto* p = static_cast<unsigned char*>(out);
	while (count > 0) {
		const ssize_t n = getrandom(p, count, 0);
		if (n < 0) {
			if (errno == EINTR) continue;
			return false;
		}
		p += n;
		count -= static_cast<size_t>(n);
	}
	return true;
#endif
}

std::string random_token(size_t bytes) {
	std::string raw(bytes, '\0');
	if (!random_bytes(raw.data(), raw.size())) return {};
	return base64url_encode(raw);
}

bool ed25519_verify(std::string_view public_key, std::string_view signature, std::string_view message) {
	if (public_key.size() != 32 || signature.size() != 64) return false;
	return crypto_ed25519_check(reinterpret_cast<const uint8_t*>(signature.data()), reinterpret_cast<const uint8_t*>(public_key.data()),
			   reinterpret_cast<const uint8_t*>(message.data()), message.size()) == 0;
}

} // namespace ed::account
