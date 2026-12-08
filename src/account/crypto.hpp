// The few cryptographic pieces the account needs (docs/cloud.md): SHA-256 (PKCE's S256, hashes of
// assets), Base64 / Base64url, hex, random bytes from the OS, and Ed25519 signature checks of the
// license (Monocypher, third_party/monocypher). Pure code: no network, no state.
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace ed::account {

std::array<uint8_t, 32> sha256(std::string_view data);
std::string sha256_hex(std::string_view data);

std::string to_hex(std::string_view bytes);

// RFC 4648 Base64 (with '=' padding) and Base64url (no padding)
std::string base64_encode(std::string_view bytes);
std::string base64url_encode(std::string_view bytes);
// either alphabet, with or without padding; nullopt for anything else (spaces, wrong length...)
std::optional<std::string> base64_decode(std::string_view text);

// `count` bytes from the operating system's generator (arc4random_buf / getrandom /
// BCryptGenRandom); false when it failed (never filled with weaker randomness)
bool random_bytes(void* out, size_t count);
// `bytes` random bytes as Base64url (an id, a PKCE verifier, a state)
std::string random_token(size_t bytes);

// An Ed25519 signature of `message` by the 32-byte `public_key` (raw bytes, 64-byte signature)
bool ed25519_verify(std::string_view public_key, std::string_view signature, std::string_view message);

} // namespace ed::account
