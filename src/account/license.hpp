// The license of a signed-in account (docs/cloud.md, "License"): issued by the backend's
// issueLicense function, signed with Ed25519, checked here offline with the public key built into
// the editor. It only unlocks the premium (company) features: the editor itself never needs it,
// nor an account, nor the network.
//
// Token: "<payload>.<signature>", both Base64url without padding; the signature is over the
// ASCII bytes of <payload>; <payload> decodes to the JSON
//   { v, kid, uid, emailHash, plan, teamId, role, features[], blocked, iat, exp, installId }
// A license is valid until `exp` (14 days after it was issued); the editor asks for a new one
// every few days while signed in, and keeps using the last one for a grace period past `exp`
// when the backend cannot be reached. Pure code: no network, no window.
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ed::account {

namespace fs = std::filesystem;

struct License {
	int version = 0;
	std::string kid, uid, email_hash, plan = "free", team_id, role, install_id;
	std::vector<std::string> features;
	bool blocked = false;
	int64_t issued_at = 0, expires_at = 0;
	bool has(std::string_view feature) const;
};

enum class LicenseCheck : uint8_t {
	Valid,        // signed by the key, for this install, not expired
	Malformed,    // not a token / not JSON / fields missing
	BadSignature, // tampered with, or signed by another key
	WrongInstall, // issued to another installation (copied from another computer)
	NotYetValid,  // issued in the future (a clock far off)
	Expired,      // past exp (see evaluate() for the grace period)
};
std::string_view check_name(LicenseCheck check);

struct Verified {
	LicenseCheck check = LicenseCheck::Malformed;
	License license; // filled when the signature is good (whatever the dates say)
};

// The token checked against the raw 32-byte public key, the install id and the time (Unix seconds).
// `install_id` empty: not checked. Clock skew of up to 10 minutes is tolerated for iat.
Verified verify_license(std::string_view token, std::string_view public_key, std::string_view install_id, int64_t now);

// "QUJD..." (standard or url Base64 of the 32 raw bytes) -> the key; empty when it is not one
std::string decode_public_key(std::string_view base64);

// What the editor makes of its license, for the interface and the premium features.
enum class Entitlement : uint8_t {
	None,     // signed out, or no license yet: the free editor (everything but the company features)
	Active,   // a valid license
	Grace,    // past exp but inside the grace period (the backend could not be reached): still on, with a notice
	Expired,  // past the grace period: premium features off until the editor reaches the backend again
	Blocked,  // the account was blocked: premium features off
	Invalid,  // a cached license that does not verify (another key, tampered, another install): ignored
};
std::string_view entitlement_name(Entitlement e);

constexpr int64_t kLicenseGraceSeconds = 3 * 86400;    // after exp
constexpr int64_t kLicenseRefreshSeconds = 3 * 86400;  // a new license is asked for after this age

struct LicenseState {
	Entitlement entitlement = Entitlement::None;
	Verified verified;
	// for the banner: why premium features are off / why there is a notice ("" none)
	std::string message;
	int64_t fetched_at = 0; // when the editor last got it from Odin Cloud (Unix seconds; 0 never)
	// whether a premium feature is unlocked now
	bool allows(std::string_view feature) const;
};

// The cached license (<config>/license.json) as the editor sees it now.
struct LicenseCache {
	std::string token;
	int64_t fetched_at = 0;
	bool blocked = false;   // the backend refused: the account is blocked
	std::string uid;        // the account it belongs to (a cache of another account is ignored)
};
std::optional<LicenseCache> load_license_cache(const fs::path& file);
bool save_license_cache(const fs::path& file, const LicenseCache& cache);

LicenseState evaluate(const std::optional<LicenseCache>& cache, std::string_view public_key, std::string_view install_id,
	std::string_view signed_in_uid, int64_t now);
// whether the editor should ask the backend for a new license now
bool needs_refresh(const std::optional<LicenseCache>& cache, const LicenseState& state, int64_t now);

} // namespace ed::account
