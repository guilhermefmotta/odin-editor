// Verifying a marketplace package (docs/plans/plugins.md G2, B4): its SHA-256 against the index,
// then the publisher's Ed25519 signature (the license's Monocypher code, account/crypto) over that
// hash, written as 64 lowercase hex characters. Publisher keys are trusted on first use: the first
// install of a publisher pins its key in <config>/plugins/keys.json; a later package signed by
// another key is refused until the user accepts the new key (a warning, never silent).
// Pure code (no network); the key store reads and writes one small JSON file.
#pragma once

#include <filesystem>
#include <map>
#include <string>
#include <string_view>

namespace ed::plugins {

namespace fs = std::filesystem;

// <config>/plugins/keys.json: { "<publisher>": "<ed25519 public key, base64>" }
struct KeyStore {
	std::map<std::string, std::string> keys;
	bool broken = false; // the file is there but cannot be read: nothing verifies until it is repaired

	static fs::path default_path();
	// a missing file is an empty store; a damaged one is `broken` (never "no key pinned yet", which
	// would trust any key again)
	static KeyStore load(const fs::path& path);
	bool save(const fs::path& path) const;
	// "" when the publisher has no pinned key yet
	std::string pinned(const std::string& publisher) const;
	void pin(const std::string& publisher, const std::string& key_b64) { keys[publisher] = key_b64; }
};

enum class Trust {
	Pinned,    // signed by the key pinned for this publisher
	FirstUse,  // the publisher's first package here: its key gets pinned on install
	Changed,   // signed by a valid key, but not the pinned one: the user must accept it
};

struct Verdict {
	bool ok = false;        // hash and signature good, and the key trusted (Pinned / FirstUse)
	bool signature_ok = false;
	Trust trust = Trust::FirstUse;
	std::string sha256;     // the package's, lowercase hex
	std::string error;      // why not ok ("" when ok)
};

// lowercase hex SHA-256 of the bytes
std::string package_sha256(std::string_view data);
// the bytes the publisher signs: the package's lowercase hex SHA-256 (64 ASCII characters)
std::string signed_message(std::string_view sha256_hex);
// both are the same 32-byte key (base64 written differently is still the same key)
bool same_key(std::string_view a_b64, std::string_view b_b64);
// a short, readable form of a key for the UI: the first 16 hex characters of its SHA-256, in groups
std::string key_fingerprint(std::string_view key_b64);

// `accept_changed`: the user agreed to the publisher's new key (a Changed key then verifies)
Verdict verify_package(std::string_view data, std::string_view expected_sha256, std::string_view signature_b64,
	const std::string& publisher, std::string_view key_b64, const KeyStore& keys, bool accept_changed = false);

} // namespace ed::plugins
