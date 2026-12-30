#include "plugins/plugin_verify.hpp"

#include "account/crypto.hpp"
#include "core/files.hpp"
#include "core/json.hpp"

#include <cctype>
#include <system_error>

namespace ed::plugins {

namespace {

std::string lower_trim(std::string_view s) {
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
	std::string out(s);
	for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	return out;
}

std::string trim(std::string_view s) {
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
	return std::string(s);
}

// a public key of small order (RFC 8032 keys never are): anyone can make "signatures" it accepts, so
// pinning one would let anybody publish in the publisher's name. The encodings, sign bit cleared
bool weak_key(std::string_view raw) {
	std::string hex = account::to_hex(std::string(raw.substr(0, 31)) + static_cast<char>(raw[31] & 0x7F));
	for (const char* weak : {
			 "0000000000000000000000000000000000000000000000000000000000000000",
			 "0100000000000000000000000000000000000000000000000000000000000000",
			 "26e8958fc2b227b045c3f489f2ef98f0d5dfac05d3c63339b13802886d53fc05",
			 "c7176a703d4dd84fba3c0b760d10670f2a2053fa2c39ccc64ec7fd7792ac037a",
			 "ecffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f",
			 "edffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f",
			 "eeffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f" })
		if (hex == weak) return true;
	return false;
}

} // namespace

fs::path KeyStore::default_path() { return files::config_dir() / "plugins" / "keys.json"; }

KeyStore KeyStore::load(const fs::path& path) {
	KeyStore store;
	std::string text;
	std::error_code ec;
	if (!files::read(path, text)) {
		store.broken = fs::exists(path, ec) || ec;
		return store;
	}
	const auto j = Json::parse(text);
	if (!j || !j->is_object()) {
		store.broken = true;
		return store;
	}
	for (const auto& [publisher, key] : j->members()) {
		if (key.is_string() && !key.as_string().empty()) store.keys[publisher] = key.as_string();
		else store.broken = true;
	}
	return store;
}

bool KeyStore::save(const fs::path& path) const {
	Json j = Json::object();
	for (const auto& [publisher, key] : keys) j.set(publisher, Json(key));
	std::error_code ec;
	fs::create_directories(path.parent_path(), ec);
	// written aside and renamed: an interrupted write never leaves half a file
	fs::path tmp = path;
	tmp += ".tmp";
	if (!files::write(tmp, j.dump() + "\n")) return false;
	fs::rename(tmp, path, ec);
	return !ec;
}

std::string KeyStore::pinned(const std::string& publisher) const {
	const auto it = keys.find(publisher);
	return it == keys.end() ? std::string() : it->second;
}

std::string package_sha256(std::string_view data) { return account::sha256_hex(data); }

std::string signed_message(std::string_view sha256_hex) { return lower_trim(sha256_hex); }

bool same_key(std::string_view a_b64, std::string_view b_b64) {
	const auto a = account::base64_decode(trim(a_b64)), b = account::base64_decode(trim(b_b64));
	return a && b && a->size() == 32 && *a == *b;
}

std::string key_fingerprint(std::string_view key_b64) {
	const auto raw = account::base64_decode(trim(key_b64));
	if (!raw) return {};
	const std::string hex = account::sha256_hex(*raw).substr(0, 16);
	std::string out;
	for (size_t i = 0; i < hex.size(); i += 4) {
		if (!out.empty()) out += ':';
		out += hex.substr(i, 4);
	}
	return out;
}

Verdict verify_package(std::string_view data, std::string_view expected_sha256, std::string_view signature_b64,
	const std::string& publisher, std::string_view key_b64, const KeyStore& keys, bool accept_changed) {
	Verdict v;
	v.sha256 = package_sha256(data);
	if (v.sha256 != lower_trim(expected_sha256)) {
		v.error = "the download does not match the index (SHA-256 differs)";
		return v;
	}
	const std::string key_text = trim(key_b64);
	const auto key = account::base64_decode(key_text);
	if (!key || key->size() != 32 || weak_key(*key)) {
		v.error = "the publisher key in the index is not an Ed25519 key";
		return v;
	}
	const auto signature = account::base64_decode(trim(signature_b64));
	if (!signature || signature->size() != 64) {
		v.error = "the package has no valid signature";
		return v;
	}
	v.signature_ok = account::ed25519_verify(*key, *signature, signed_message(v.sha256));
	if (!v.signature_ok) {
		v.error = "the publisher's signature does not verify";
		return v;
	}
	const std::string pinned = keys.pinned(publisher);
	if (keys.broken) {
		v.error = "the pinned publisher keys (plugins/keys.json) cannot be read: repair or delete the file";
		return v;
	}
	v.trust = pinned.empty() ? Trust::FirstUse : same_key(pinned, key_text) ? Trust::Pinned : Trust::Changed;
	if (v.trust == Trust::Changed && !accept_changed) {
		v.error = "the publisher \xE2\x80\x9C" + publisher + "\xE2\x80\x9D signs with a new key (" + key_fingerprint(key_text) +
			", was " + key_fingerprint(pinned) + ")";
		return v;
	}
	v.ok = true;
	return v;
}

} // namespace ed::plugins
