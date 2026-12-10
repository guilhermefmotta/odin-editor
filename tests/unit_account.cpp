// Odin Cloud's client side (src/account, docs/cloud.md): SHA-256 / Base64, PKCE (RFC 7636's own
// example), the browser's way back (loopback request, odin://auth, e-mail links), the license
// (valid, tampered, expired, grace, wrong key, another install, blocked), the secure store (memory,
// the 0600 file, the platform's store under a test service name, removed afterwards), the account
// core against a fake backend (sign-in, token refresh, license, blocked, revoked), the Team
// Workspace's local side (what is published, what a pull writes).
//
// With ODIN_CLOUD=emulator (cloud/: ODIN_CPP_E2E=<this binary> npm run test:e2e:cpp) it also runs
// end to end against the Firebase emulators: sign-in with the Auth emulator, issueLicense,
// the license checked here with the emulator's public key, teamInfo / teamPush / teamPull.
#include "account/account_core.hpp"
#include "account/account_view.hpp"
#include "account/cloud_config.hpp"
#include "account/crypto.hpp"
#include "account/device.hpp"
#include "account/http.hpp"
#include "account/license.hpp"
#include "account/oauth.hpp"
#include "account/secure_store.hpp"
#include "account/team_workspace.hpp"
#include "core/files.hpp"

extern "C" {
#include "monocypher-ed25519.h"
}

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <algorithm>
#include <map>
#include <set>
#include <string>

#ifndef _WIN32
#include <sys/stat.h>
#endif
#ifdef __APPLE__
#include <Security/Security.h>
#endif

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(condition)                                                                       \
	do {                                                                                       \
		++g_checks;                                                                            \
		if (!(condition)) {                                                                    \
			++g_failures;                                                                      \
			std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #condition); \
		}                                                                                      \
	} while (0)

namespace fs = std::filesystem;
using namespace ed;
using namespace ed::account;

void write(const fs::path& file, const std::string& text) {
	std::error_code error;
	fs::create_directories(file.parent_path(), error);
	std::ofstream(file, std::ios::binary) << text;
}

std::string read(const fs::path& file) {
	std::string text;
	files::read(file, text);
	return text;
}

// a test signing key (never the real one): seed 1..32
struct Signer {
	uint8_t secret[64], public_key[32];
	explicit Signer(uint8_t first = 1) {
		uint8_t seed[32];
		for (int i = 0; i < 32; ++i) seed[i] = static_cast<uint8_t>(first + i);
		crypto_ed25519_key_pair(secret, public_key, seed);
	}
	std::string pub() const { return std::string(reinterpret_cast<const char*>(public_key), 32); }
	std::string sign(const Json& payload) const {
		const std::string b64 = base64url_encode(payload.dump());
		uint8_t sig[64];
		crypto_ed25519_sign(sig, secret, reinterpret_cast<const uint8_t*>(b64.data()), b64.size());
		return b64 + "." + base64url_encode(std::string(reinterpret_cast<const char*>(sig), 64));
	}
};

constexpr int64_t kNow = 1800000000;
const std::string kInstall = "install-0123456789abcdef";

Json payload(const std::string& uid = "u1", int64_t iat = kNow - 3600, const std::string& plan = "team", bool blocked = false) {
	Json features = Json::array();
	if (plan == "team") features.push("team_workspace");
	return Json::object({ { "v", 1 }, { "kid", "test" }, { "uid", uid }, { "emailHash", sha256_hex("a@b.c") }, { "plan", plan }, { "teamId", "acme" },
		{ "role", "admin" }, { "features", std::move(features) }, { "blocked", blocked }, { "iat", static_cast<long long>(iat) },
		{ "exp", static_cast<long long>(iat + 14 * 86400) }, { "installId", kInstall } });
}

// ------------------------------------------------------------------ crypto

void test_crypto() {
	CHECK(sha256_hex("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
	CHECK(sha256_hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
	// two blocks (the padding crosses a block boundary)
	CHECK(sha256_hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") == "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
	CHECK(sha256_hex(std::string(1000000, 'a')) == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
	CHECK(base64_encode("foobar") == "Zm9vYmFy");
	CHECK(base64_encode("fo") == "Zm8=");
	CHECK(base64url_encode("\xfb\xff") == "-_8");
	CHECK(base64_decode("Zm8=").value_or("") == "fo");
	CHECK(base64_decode("Zm8").value_or("") == "fo");
	CHECK(base64_decode("-_8").value_or("") == "\xfb\xff");
	CHECK(!base64_decode("Zm8!").has_value());
	CHECK(!base64_decode("Z").has_value());
	CHECK(!base64_decode("Zm9=").has_value()); // non-zero leftover bits: not the one spelling
	std::set<std::string> tokens;
	for (int i = 0; i < 50; ++i) tokens.insert(random_token(16));
	CHECK(tokens.size() == 50);
	CHECK(random_token(24).size() == 32);
	Signer s;
	CHECK(ed25519_verify(s.pub(), base64_decode(s.sign(Json::object({ { "a", 1 } })).substr(s.sign(Json::object({ { "a", 1 } })).find('.') + 1)).value_or(""),
		base64url_encode(Json::object({ { "a", 1 } }).dump())));
	CHECK(!ed25519_verify("short", std::string(64, 'x'), "m"));
}

// ------------------------------------------------------------------ PKCE, URLs

void test_oauth() {
	// RFC 7636, appendix B
	CHECK(s256_challenge("dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk") == "E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM");
	const Pkce a = make_pkce(), b = make_pkce();
	CHECK(valid_verifier(a.verifier));
	CHECK(a.verifier != b.verifier && a.state != b.state);
	CHECK(a.challenge == s256_challenge(a.verifier));
	CHECK(!valid_verifier("short"));
	CHECK(!valid_verifier(std::string(43, '+')));

	CHECK(url_encode("a b&c=d/é") == "a%20b%26c%3Dd%2F%C3%A9");
	CHECK(url_decode("a%20b+c%2") == "a b c%2");
	const auto q = parse_query("?code=4%2F0A&state=xyz&code=second&flag#frag");
	CHECK(q.at("code") == "4/0A" && q.at("state") == "xyz" && q.count("flag") && q.at("flag").empty());
	CHECK(build_query({ { "b", "2 2" }, { "a", "1" } }) == "a=1&b=2%202");

	const std::string url = authorization_url("https://accounts.google.com/o/oauth2/v2/auth", "cid.apps.googleusercontent.com", "http://127.0.0.1:5555/callback",
		"openid email", a, { { "prompt", "select_account" } });
	const auto uq = parse_query(url.substr(url.find('?') + 1));
	CHECK(uq.at("code_challenge") == a.challenge && uq.at("code_challenge_method") == "S256" && uq.at("state") == a.state);
	CHECK(uq.at("redirect_uri") == "http://127.0.0.1:5555/callback" && uq.at("response_type") == "code" && uq.at("prompt") == "select_account");
	CHECK(uq.count("code_verifier") == 0); // the verifier never leaves the editor before the exchange

	auto cb = parse_loopback_request("GET /callback?code=abc&state=" + a.state + " HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n");
	CHECK(cb && cb->path == "/callback" && cb->code() == "abc");
	CHECK(cb && callback_matches(*cb, a.state));
	CHECK(cb && !callback_matches(*cb, b.state));
	CHECK(cb && !callback_matches(*cb, ""));
	CHECK(!parse_loopback_request("POST /callback HTTP/1.1\r\n"));
	CHECK(!parse_loopback_request("GET callback HTTP/1.1\r\n"));
	CHECK(!parse_loopback_request("garbage"));
	auto denied = parse_loopback_request("GET /callback?error=access_denied&state=" + a.state + " HTTP/1.1\r\n\r\n");
	CHECK(denied && !callback_matches(*denied, a.state));

	auto app = parse_app_url("odin://auth?code=c1&state=s1");
	CHECK(app && app->path == "auth" && app->code() == "c1" && app->state() == "s1");
	auto app2 = parse_app_url("ODIN://auth/email/?oobCode=xyz");
	CHECK(app2 && app2->path == "auth/email" && app2->get("oobCode") == "xyz");
	CHECK(!parse_app_url("odin://inbox/123"));
	CHECK(!parse_app_url("https://auth?code=1"));

	CHECK(email_link_code("http://localhost:4567/email?apiKey=k&oobCode=OOB1&mode=signIn&lang=en") == "OOB1");
	CHECK(email_link_code("https://odin-editor-app.firebaseapp.com/__/auth/action?apiKey=k&mode=signIn&oobCode=OOB2&continueUrl=http%3A%2F%2Flocalhost%3A1%2Femail") == "OOB2");
	CHECK(email_link_code("https://x.page.link/?link=https%3A%2F%2Fodin.firebaseapp.com%2F__%2Fauth%2Faction%3Fmode%3DsignIn%26oobCode%3DOOB3") == "OOB3");
	CHECK(email_link_code("https://odin.firebaseapp.com/__/auth/action?mode=resetPassword&oobCode=NOPE").empty());
	CHECK(email_link_code("just text").empty());

	const std::string page = loopback_response(true, "<script>x</script>");
	CHECK(page.starts_with("HTTP/1.1 200 OK\r\n"));
	CHECK(page.find("<script>x") == std::string::npos && page.find("&lt;script&gt;") != std::string::npos);
	CHECK(loopback_response(false, "no").starts_with("HTTP/1.1 400"));

	HttpRequest r;
	r.method = "POST";
	r.url = "https://h/x?key=1";
	r.headers = { { "Authorization", "Bearer t\"ok" } };
	r.body = "{\"a\":\"b\\\\c\"}\n@x";
	const std::string conf = curl_config(r);
	CHECK(conf.find("header = \"Authorization: Bearer t\\\"ok\"") != std::string::npos);
	CHECK(conf.find("data-raw = \"{\\\"a\\\":\\\"b\\\\\\\\c\\\"}\\n@x\"") != std::string::npos);
}

// ------------------------------------------------------------------ license

void test_license(const fs::path& dir) {
	Signer key, other(77);
	const std::string token = key.sign(payload());
	Verified v = verify_license(token, key.pub(), kInstall, kNow);
	CHECK(v.check == LicenseCheck::Valid);
	CHECK(v.license.uid == "u1" && v.license.plan == "team" && v.license.has("team_workspace") && v.license.team_id == "acme" && v.license.role == "admin");
	CHECK(v.license.expires_at - v.license.issued_at == 14 * 86400);
	// tampered: the payload changed after signing (plan free -> team), or the signature changed
	{
		const std::string free_token = key.sign(payload("u1", kNow - 3600, "free"));
		const std::string forged = base64url_encode(payload().dump()) + free_token.substr(free_token.find('.'));
		CHECK(verify_license(forged, key.pub(), kInstall, kNow).check == LicenseCheck::BadSignature);
		std::string flipped = token;
		flipped[flipped.size() - 5] = flipped[flipped.size() - 5] == 'A' ? 'B' : 'A';
		CHECK(verify_license(flipped, key.pub(), kInstall, kNow).check != LicenseCheck::Valid);
	}
	// another key
	CHECK(verify_license(token, other.pub(), kInstall, kNow).check == LicenseCheck::BadSignature);
	CHECK(verify_license(other.sign(payload()), key.pub(), kInstall, kNow).check == LicenseCheck::BadSignature);
	// expired, not yet valid, another installation, malformed
	CHECK(verify_license(token, key.pub(), kInstall, kNow + 15 * 86400).check == LicenseCheck::Expired);
	CHECK(verify_license(key.sign(payload("u1", kNow + 86400)), key.pub(), kInstall, kNow).check == LicenseCheck::NotYetValid);
	CHECK(verify_license(token, key.pub(), "another-install-id-123", kNow).check == LicenseCheck::WrongInstall);
	CHECK(verify_license("", key.pub(), kInstall, kNow).check == LicenseCheck::Malformed);
	CHECK(verify_license("a.b.c", key.pub(), kInstall, kNow).check == LicenseCheck::Malformed);
	CHECK(verify_license(key.sign(Json::object({ { "v", 1 } })), key.pub(), kInstall, kNow).check == LicenseCheck::Malformed);
	CHECK(decode_public_key(base64_encode(key.pub())) == key.pub());
	CHECK(decode_public_key("too-short").empty());

	// what the editor makes of it
	const fs::path file = dir / "license.json";
	CHECK(save_license_cache(file, { token, kNow - 3600, false, "u1" }));
	auto cache = load_license_cache(file);
	CHECK(cache && cache->token == token && cache->uid == "u1");
	LicenseState s = evaluate(cache, key.pub(), kInstall, "u1", kNow);
	CHECK(s.entitlement == Entitlement::Active && s.allows("team_workspace") && !s.allows("other"));
	CHECK(!needs_refresh(cache, s, kNow));
	CHECK(needs_refresh(cache, s, kNow + 3 * 86400));
	// signed out / another account
	CHECK(evaluate(cache, key.pub(), kInstall, "", kNow).entitlement == Entitlement::None);
	CHECK(evaluate(cache, key.pub(), kInstall, "u2", kNow).entitlement == Entitlement::None);
	// grace, then expired
	s = evaluate(cache, key.pub(), kInstall, "u1", kNow + 14 * 86400 + 3600);
	CHECK(s.entitlement == Entitlement::Grace && s.allows("team_workspace") && !s.message.empty());
	s = evaluate(cache, key.pub(), kInstall, "u1", kNow + 18 * 86400);
	CHECK(s.entitlement == Entitlement::Expired && !s.allows("team_workspace") && !s.message.empty());
	// wrong key / tampered cache: ignored
	CHECK(evaluate(cache, other.pub(), kInstall, "u1", kNow).entitlement == Entitlement::Invalid);
	CHECK(!evaluate(cache, other.pub(), kInstall, "u1", kNow).allows("team_workspace"));
	// copied from another computer
	CHECK(evaluate(cache, key.pub(), "some-other-install-id", "u1", kNow).entitlement == Entitlement::Invalid);
	// blocked: by the backend's refusal, or in the payload
	LicenseCache blocked{ "", kNow, true, "u1" };
	s = evaluate(blocked, key.pub(), kInstall, "u1", kNow);
	CHECK(s.entitlement == Entitlement::Blocked && !s.allows("team_workspace") && !s.message.empty());
	CHECK(needs_refresh(blocked, s, kNow));
	LicenseCache flagged{ key.sign(payload("u1", kNow - 3600, "team", true)), kNow, false, "u1" };
	CHECK(evaluate(flagged, key.pub(), kInstall, "u1", kNow).entitlement == Entitlement::Blocked);
	CHECK(!evaluate(flagged, key.pub(), kInstall, "u1", kNow).allows("team_workspace"));
	// a free license: valid, nothing unlocked
	LicenseCache free_cache{ key.sign(payload("u1", kNow - 3600, "free")), kNow, false, "u1" };
	s = evaluate(free_cache, key.pub(), kInstall, "u1", kNow);
	CHECK(s.entitlement == Entitlement::Active && !s.allows("team_workspace"));
	CHECK(evaluate(std::nullopt, key.pub(), kInstall, "u1", kNow).entitlement == Entitlement::None);
}

// ------------------------------------------------------------------ secure store

void test_store(const fs::path& dir) {
	MemoryStore m;
	std::string v;
	CHECK(!m.get("k", v));
	CHECK(m.set("k", "secret") && m.get("k", v) && v == "secret");
	CHECK(m.erase("k") && !m.get("k", v));

	FileStore f(dir / "store" / "credentials.json");
	CHECK(!f.get("refresh-token", v));
	CHECK(f.set("refresh-token", "rt-1\"\\x"));
	CHECK(f.set("other", "2"));
	CHECK(f.get("refresh-token", v) && v == "rt-1\"\\x");
#ifndef _WIN32
	struct stat st {};
	CHECK(::stat(f.file().c_str(), &st) == 0 && (st.st_mode & 0777) == 0600);
#endif
	CHECK(f.erase("refresh-token") && !f.get("refresh-token", v) && f.get("other", v));
	CHECK(f.erase("other") && !fs::exists(f.file()));
	CHECK(f.erase("never"));

	// the platform's store, under a service of its own, emptied afterwards (never the real one);
	// macOS: never a dialog (a locked keychain fails the check instead)
#ifdef __APPLE__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
	SecKeychainSetUserInteractionAllowed(false);
#pragma clang diagnostic pop
#endif
	const std::string service = "dev.odin.test." + random_token(6);
	if (auto p = make_platform_store(service)) {
		std::printf("secure store: %s (service %s)\n", p->name().c_str(), service.c_str());
		const bool stored = p->set("unit-test", "value-1");
		CHECK(stored);
		if (stored) {
			CHECK(p->get("unit-test", v) && v == "value-1");
			CHECK(p->set("unit-test", "value-2") && p->get("unit-test", v) && v == "value-2");
			CHECK(p->erase("unit-test"));
			CHECK(!p->get("unit-test", v));
		}
		p->erase("unit-test");
	} else {
		std::printf("secure store: no platform store here (the file is used)\n");
	}
	// ODIN_SECURE_STORE=file
#ifdef _WIN32
	_putenv_s("ODIN_SECURE_STORE", "file");
#else
	::setenv("ODIN_SECURE_STORE", "file", 1);
#endif
	CHECK(make_secure_store("dev.odin.account", dir / "forced.json")->name() == "file");
#ifdef _WIN32
	_putenv_s("ODIN_SECURE_STORE", "");
#else
	::unsetenv("ODIN_SECURE_STORE");
#endif
}

// ------------------------------------------------------------------ cloud config

void test_config() {
	const std::string json = R"({"projectId":"odin-editor-app","apiKey":"AIza-x","functionsRegion":"us-central1",
		"licensePublicKey":"AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8=","google":{"clientId":"g1","clientSecret":"gs"},"github":{"clientId":""},
		"emulator":{"projectId":"demo-x","apiKey":"fake","authHost":"127.0.0.1:9099"}})";
	const CloudConfig c = parse_cloud_config(json, false);
	CHECK(c.configured() && c.google() && !c.github() && !c.emulator);
	CHECK(c.functions_url == "https://us-central1-odin-editor-app.cloudfunctions.net");
	CHECK(c.function_url("issueLicense") == "https://us-central1-odin-editor-app.cloudfunctions.net/issueLicense");
	CHECK(c.identity_url == "https://identitytoolkit.googleapis.com/v1");
	const CloudConfig e = parse_cloud_config(json, true);
	CHECK(e.emulator && e.project_id == "demo-x" && e.identity_url == "http://127.0.0.1:9099/identitytoolkit.googleapis.com/v1");
	CHECK(e.functions_url == "http://127.0.0.1:5001/demo-x/us-central1");
	CHECK(!parse_cloud_config("not json", false).configured());
	// the committed file: valid JSON, public values only
	const CloudConfig built = parse_cloud_config(embedded_cloud_json(), false);
	CHECK(built.project_id == "odin-editor-app");
	CHECK(std::string(embedded_cloud_json()).find("PRIVATE") == std::string::npos);
}

// ------------------------------------------------------------------ account core against a fake backend

struct FakeCloud {
	Signer key;
	int refreshes = 0, licenses = 0, revokes = 0;
	bool blocked = false, revoke = false, offline = false;
	// what Odin Cloud says about the device: "" ok, "device_limit", "device_revoked", "device_blocked", "version_unsupported"
	std::string device_refusal;
	Json last_license_request;
	std::vector<std::string> revoked_hashes;
	int64_t now = kNow;
	Json devices_json() const {
		Json list = Json::array();
		for (const char* h : { "b", "c", "d" }) {
			const std::string hash(64, h[0]);
			const bool gone = std::find(revoked_hashes.begin(), revoked_hashes.end(), hash) != revoked_hashes.end();
			list.push(Json::object({ { "hash", hash }, { "name", std::string("Computer ") + h }, { "os", "windows" }, { "version", "v1.5.0" },
				{ "lastSeen", static_cast<double>((now - 3600) * 1000) }, { "firstSeen", static_cast<double>((now - 86400) * 1000) }, { "revoked", gone },
				{ "active", !gone }, { "current", false }, { "lastIpCountry", "BR" } }));
		}
		return list;
	}
	HttpResponse operator()(const HttpRequest& r) {
		if (offline) return { 0, "", "Could not resolve host" };
		const auto body = Json::parse(r.body);
		if (r.url.find("accounts:signInWithPassword") != std::string::npos) {
			if ((*body)["password"].as_string() != "pw")
				return { 400, R"({"error":{"code":400,"message":"INVALID_LOGIN_CREDENTIALS"}})", "" };
			return { 200, Json::object({ { "localId", "u1" }, { "email", (*body)["email"].as_string() }, { "idToken", "id-1" }, { "refreshToken", "rt-1" }, { "expiresIn", "3600" } }).dump(), "" };
		}
		if (r.url.find("/token?key=") != std::string::npos) {
			++refreshes;
			if (revoke) return { 400, R"({"error":{"code":400,"message":"TOKEN_EXPIRED"}})", "" };
			return { 200, Json::object({ { "id_token", "id-" + std::to_string(refreshes + 1) }, { "refresh_token", "rt-2" }, { "expires_in", "3600" }, { "user_id", "u1" } }).dump(), "" };
		}
		if (r.url.ends_with("/issueLicense")) {
			++licenses;
			bool authed = false;
			for (const auto& [k, v] : r.headers) authed |= k == "Authorization" && v.starts_with("Bearer id-");
			if (!authed) return { 401, R"({"error":{"status":"UNAUTHENTICATED","message":"no token"}})", "" };
			if (blocked) return { 403, R"({"error":{"status":"PERMISSION_DENIED","message":"account blocked","details":{"reason":"blocked"}}})", "" };
			last_license_request = (*body)["data"];
			Json p = payload("u1", now - 60);
			p.set("installId", (*body)["data"]["installId"].as_string());
			p.set("deviceHash", (*body)["data"]["device"]["hash"].as_string());
			p.set("status", "ok");
			p.set("statusMessage", "");
			if (device_refusal == "device_limit" && revoked_hashes.empty()) {
				const Json details = Json::object({ { "reason", "device_limit" }, { "limit", 3 }, { "devices", devices_json() } });
				return { 400, Json::object({ { "error", Json::object({ { "status", "FAILED_PRECONDITION" }, { "message", "device limit reached" }, { "details", details } }) } }).dump(), "" };
			}
			if (device_refusal == "device_revoked" || device_refusal == "device_blocked")
				return { 403, Json::object({ { "error", Json::object({ { "status", "PERMISSION_DENIED" }, { "message", "no" }, { "details", Json::object({ { "reason", device_refusal } }) } }) } }).dump(), "" };
			if (device_refusal == "version_unsupported") {
				p.set("features", Json::array());
				p.set("status", "version_unsupported");
				p.set("statusMessage", "Odin 1.4.0 has a bug: update.");
				const Json details = Json::object({ { "reason", "version_unsupported" }, { "license", key.sign(p) } });
				return { 400, Json::object({ { "error", Json::object({ { "status", "FAILED_PRECONDITION" }, { "message", "Odin 1.4.0 has a bug: update." }, { "details", details } }) } }).dump(), "" };
			}
			return { 200, Json::object({ { "result", Json::object({ { "license", key.sign(p) } }) } }).dump(), "" };
		}
		if (r.url.ends_with("/listDevices") || r.url.ends_with("/revokeDevice")) {
			if (r.url.ends_with("/revokeDevice")) {
				++revokes;
				revoked_hashes.push_back((*body)["data"]["deviceHash"].as_string());
			}
			return { 200, Json::object({ { "result", Json::object({ { "limit", 3 }, { "active", 3 - static_cast<int>(revoked_hashes.size()) }, { "enforced", true }, { "devices", devices_json() } }) } }).dump(), "" };
		}
		return { 404, "{}", "" };
	}
};

void test_core(const fs::path& dir) {
	auto cloud = std::make_shared<FakeCloud>();
	CloudConfig config;
	config.api_key = "k";
	config.functions_url = "https://f";
	config.identity_url = "https://id";
	config.securetoken_url = "https://st";
	config.public_key = cloud->key.pub();
	auto store = std::make_unique<MemoryStore>();
	MemoryStore* raw_store = store.get();
	const AccountPaths paths = AccountPaths::in(dir / "core");
	AccountCore core(FirebaseApi(config, [cloud](const HttpRequest& r) { return (*cloud)(r); }), std::move(store), paths, [cloud] { return cloud->now; });

	CHECK(!core.load() && !core.signed_in());
	CHECK(core.license().entitlement == Entitlement::None);
	const std::string install = core.install_id();
	CHECK(install.size() >= 16 && core.install_id() == install && read(paths.install_id_file).starts_with(install));

	// a wrong password, then the right one
	AuthResult bad = core.api().sign_in_password("a@b.c", "nope", kNow);
	CHECK(!bad.ok && bad.code == "INVALID_LOGIN_CREDENTIALS" && bad.message.find("password") != std::string::npos);
	AuthResult ok = core.api().sign_in_password("a@b.c", "pw", kNow);
	CHECK(ok.ok && ok.session.uid == "u1" && ok.session.provider == "password");
	std::string error;
	ok.session.photo_url = "https://lh3.googleusercontent.com/a/pic"; // what signInWithIdp returns for Google / GitHub
	CHECK(core.adopt(ok.session, error));
	CHECK(raw_store->values["refresh-token"] == "rt-1");
	CHECK(read(paths.account_file).find("rt-1") == std::string::npos); // the token is not in account.json
	CHECK(core.session().refresh_token.empty());                          // nor handed out

	// the license
	LicenseState s = core.refresh_license(true, error);
	CHECK(error.empty() && s.entitlement == Entitlement::Active && s.allows("team_workspace"));
	CHECK(s.verified.license.install_id == install);
	CHECK(cloud->licenses == 1);
	CHECK(!core.license_due());
	core.refresh_license(false, error); // not due: no call
	CHECK(cloud->licenses == 1);

	// the next start: the session from disk, no network
	AccountCore again(FirebaseApi(config, [cloud](const HttpRequest& r) { return (*cloud)(r); }), std::make_unique<MemoryStore>(*raw_store), paths,
		[cloud] { return cloud->now; });
	CHECK(again.load() && again.signed_in() && again.session().email == "a@b.c");
	CHECK(again.session().photo_url == "https://lh3.googleusercontent.com/a/pic"); // the avatar survives a restart
	CHECK(again.license().entitlement == Entitlement::Active);
	// offline for three weeks: grace, then expired; the free editor is unaffected (nothing else to check here)
	cloud->offline = true;
	cloud->now = kNow + 15 * 86400;
	CHECK(again.license_due());
	error.clear();
	s = again.refresh_license(false, error);
	CHECK(!error.empty() && s.entitlement == Entitlement::Grace);
	CHECK(again.signed_in()); // a network failure never signs out
	cloud->now = kNow + 20 * 86400;
	CHECK(again.license().entitlement == Entitlement::Expired && !again.license().allows("team_workspace"));
	// back online: renewed (the ID token is refreshed first, the refresh token rotated)
	cloud->offline = false;
	error.clear();
	s = again.refresh_license(false, error);
	CHECK(error.empty() && s.entitlement == Entitlement::Active);
	CHECK(cloud->refreshes >= 1);
	// blocked by an admin
	cloud->blocked = true;
	error.clear();
	s = again.refresh_license(true, error);
	CHECK(s.entitlement == Entitlement::Blocked && !s.allows("team_workspace") && !error.empty());
	cloud->blocked = false;
	error.clear();
	CHECK(again.refresh_license(true, error).entitlement == Entitlement::Active);
	// the refresh token revoked (account disabled): signed out, the license gone
	cloud->revoke = true;
	cloud->now += 7200; // the ID token expired
	error.clear();
	CHECK(!again.ensure_token(error) && !again.signed_in());
	CHECK(again.license().entitlement == Entitlement::None);
	cloud->revoke = false;
	// sign out: token, account and license gone, the install id kept
	core.sign_out();
	CHECK(!core.signed_in() && raw_store->values.count("refresh-token") == 0);
	CHECK(!fs::exists(paths.account_file) && !fs::exists(paths.license_file) && fs::exists(paths.install_id_file));
	// a store that refuses the token: not signed in
	auto failing = std::make_unique<MemoryStore>();
	failing->fail_writes = true;
	AccountCore broken(FirebaseApi(config, [cloud](const HttpRequest& r) { return (*cloud)(r); }), std::move(failing), AccountPaths::in(dir / "broken"));
	error.clear();
	CHECK(!broken.adopt(ok.session, error) && !error.empty() && !broken.signed_in());
}

// ------------------------------------------------------------------ team workspace, local side

void test_team(const fs::path& dir) {
	const LocalPaths paths = LocalPaths::in(dir / "team");
	write(paths.teammates_dir / "revi.md", "---\nname: revi\nmascot: fox\ncolor: \"#f97316\"\n---\nReview.\n");
	write(paths.teammates_dir / "revi.memory.md", "notes: never published");
	write(paths.skills_dir / "deploy" / "SKILL.md", "---\nname: deploy\ndescription: d\n---\nSteps.\n");
	write(paths.skills_dir / "deploy" / "scripts" / "go.sh", "echo go\n");
	write(paths.approval_rules_file, R"J({"rules":[{"id":"r1","rule":"Bash(go test:*)","decision":"allow"}]})J");
	write(paths.routines_file, "[[routine]]\nname = \"Nightly check\"\ntrigger = \"schedule\"\nwhen = \"every day at 09:00\"\nprompt = \"check\"\nenabled = true\n");

	const auto local = collect_local(paths);
	std::set<std::string> keys;
	for (const auto& a : local) keys.insert(a.key());
	CHECK(keys.count("teammate__revi") && keys.count("skill__deploy") && keys.count("approval_rules__rules") && keys.count("routine__Nightly-check"));
	CHECK(!keys.count("teammate__revi.memory"));
	for (const auto& a : local) {
		CHECK(valid_asset_name(a.name));
		if (a.kind == "skill") CHECK(a.files.size() == 1 && a.files[0].first == "scripts/go.sh");
		if (a.kind == "routine") CHECK(a.content.find("enabled = false") != std::string::npos); // published as a template
		const Json j = asset_to_json(a);
		CHECK(j["kind"].as_string() == a.kind && j["content"].as_string() == a.content);
	}
	CHECK(asset_name_of("My Skill!") == "My-Skill" && asset_name_of("..") .empty() && !valid_asset_name("../x") && !valid_asset_name(""));

	// a pull on another computer
	const LocalPaths other = LocalPaths::in(dir / "member");
	write(other.teammates_dir / "revi.md", "my own revi\n");
	write(other.approval_rules_file, R"J({"rules":[{"id":"mine","rule":"Read","decision":"allow"}]})J");
	std::vector<TeamAsset> pulled = local;
	for (auto& a : pulled) {
		a.version = 3;
		a.updated_at = 1700000000000;
	}
	TeamAsset evil;
	evil.kind = "skill";
	evil.name = "evil";
	evil.content = "---\nname: evil\n---\n";
	evil.files = { { "../../outside.txt", "x" }, { "/abs", "x" }, { "ok/file.md", "fine" } };
	evil.version = 1;
	pulled.push_back(evil);
	SyncState state;
	ApplyReport report = apply_pulled(other, pulled, state, 1700000000001);
	CHECK(report.added >= 3 && report.updated >= 2);
	CHECK(read(other.teammates_dir / "revi.md") == read(paths.teammates_dir / "revi.md"));
	CHECK(fs::exists(other.state_dir / "backup" / "1700000000001" / "revi.md")); // the member's own revi, kept
	CHECK(read(other.skills_dir / "deploy" / "scripts" / "go.sh") == "echo go\n");
	CHECK(read(other.skills_dir / "evil" / "ok" / "file.md") == "fine");
	CHECK(!fs::exists(dir / "outside.txt") && !fs::exists(other.skills_dir / "outside.txt") && !fs::exists("/abs"));
	const std::string rules = read(other.approval_rules_file);
	CHECK(rules.find("\"mine\"") != std::string::npos && rules.find("go test") != std::string::npos);
	const std::string routines = read(other.routines_file);
	CHECK(routines.find("Nightly check") != std::string::npos && routines.find("enabled = false") != std::string::npos);
	CHECK(state.last_pull == 1700000000000 && state.assets.at("teammate__revi").first == 3);
	CHECK(state.save(other.state_file()) && SyncState::load(other.state_file()).assets.size() == state.assets.size());

	// the same versions again: nothing to do
	report = apply_pulled(other, pulled, state, 1700000000002);
	CHECK(report.added == 0 && report.updated == 0 && report.unchanged == static_cast<int>(pulled.size()));
	// a newer approval rules: merged, nothing duplicated
	for (auto& a : pulled)
		if (a.kind == "approval_rules") a.version = 4;
	apply_pulled(other, pulled, state, 1700000000003);
	size_t count = 0;
	for (size_t at = 0; (at = read(other.approval_rules_file).find("go test", at)) != std::string::npos; ++at) ++count;
	CHECK(count == 1);
	// the team deletes revi: removed, as it was pulled and not changed since
	TeamAsset gone;
	gone.kind = "teammate";
	gone.name = "revi";
	gone.deleted = true;
	gone.version = 5;
	report = apply_pulled(other, { gone }, state, 1700000000004);
	CHECK(report.removed == 1 && !fs::exists(other.teammates_dir / "revi.md"));
	CHECK(state.assets.count("teammate__revi") == 0);

	// teamInfo's result
	const auto info = parse_team_info(*Json::parse(R"({"team":{"id":"acme","name":"Acme","plan":"team","seats":5,"seatsUsed":2,
		"billingStatus":"active","role":"admin","entitled":true},"members":[{"uid":"u1","email":"a@acme.io","role":"admin"}],
		"assets":[{"kind":"skill","name":"deploy","version":2,"updatedAt":1,"updatedBy":"u1"}]})"));
	CHECK(info.in_team && info.admin() && info.seats == 5 && info.seats_used == 2 && info.members.size() == 1 && info.assets.size() == 1);
	CHECK(!parse_team_info(*Json::parse(R"({"team":null})")).in_team);
}

// ------------------------------------------------------------------ end to end, against the emulators

void test_emulator(const fs::path& dir) {
	const CloudConfig& config = cloud_config();
	std::printf("e2e: %s, functions %s\n", config.identity_url.c_str(), config.functions_url.c_str());
	CHECK(config.emulator && config.public_key.size() == 32);
	const AccountPaths paths = AccountPaths::in(dir / "e2e");
	auto store = std::make_unique<MemoryStore>();
	AccountCore core(FirebaseApi(config, curl_http), std::move(store), paths);
	const int64_t now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();

	// sign in with the Auth emulator (the seed made this user an admin of e2e-team)
	AuthResult wrong = core.api().sign_in_password("e2e@odin.test", "wrong-password", now);
	CHECK(!wrong.ok);
	AuthResult r = core.api().sign_in_password("e2e@odin.test", "e2e-password-1", now);
	CHECK(r.ok);
	if (!r.ok) {
		std::fprintf(stderr, "e2e sign-in failed: %s (%s)\n", r.message.c_str(), r.code.c_str());
		return;
	}
	std::string error;
	CHECK(core.adopt(r.session, error));
	// the token refresh path, for real
	{
		Session s = r.session;
		AuthResult refreshed = core.api().refresh(s, now);
		CHECK(refreshed.ok && !refreshed.session.id_token.empty());
	}
	// issueLicense -> verified here, offline, with the emulator's public key
	LicenseState s = core.refresh_license(true, error);
	if (!error.empty()) std::fprintf(stderr, "e2e license: %s\n", error.c_str());
	CHECK(s.entitlement == Entitlement::Active);
	CHECK(s.verified.license.plan == "team" && s.allows("team_workspace") && s.verified.license.team_id == "e2e-team");
	CHECK(s.verified.license.expires_at - s.verified.license.issued_at == 14 * 86400);
	CHECK(s.verified.license.email_hash == sha256_hex("e2e@odin.test"));
	const auto cache = load_license_cache(paths.license_file);
	CHECK(cache && verify_license(cache->token, config.public_key, "another-installation-0000", now).check == LicenseCheck::WrongInstall);
	// the license is bound to this device; listDevices marks it
	CHECK(s.verified.license.device_hash == core.device().hash && s.verified.license.status == "ok");
	CHECK(cache && verify_license(cache->token, config.public_key, core.install_id(), now, std::string(64, '0')).check == LicenseCheck::WrongDevice);
	DeviceList devices;
	CHECK(core.list_devices(devices, error));
	CHECK(devices.limit == 3 && devices.enforced && devices.active >= 1);
	CHECK(!devices.devices.empty() && devices.devices[0].current && devices.devices[0].hash == core.device().hash);
	// a bad install id is refused by the backend
	CallResult bad = core.call("issueLicense", Json::object({ { "installId", "x" } }));
	CHECK(!bad.ok && bad.status == "INVALID_ARGUMENT");
	// no token: refused
	CallResult anon = core.api().call("issueLicense", Json::object({ { "installId", core.install_id() } }), "");
	CHECK(!anon.ok && anon.status == "UNAUTHENTICATED");

	// the Team Workspace: info, publish (admin), pull into a fresh folder
	CallResult info = core.call("teamInfo", Json::object());
	CHECK(info.ok);
	const TeamInfo team = parse_team_info(info.result);
	CHECK(team.in_team && team.id == "e2e-team" && team.admin() && team.entitled && team.seats == 5);
	TeamAsset a;
	a.kind = "teammate";
	a.name = "e2e-revi";
	a.content = "---\nname: e2e-revi\nmascot: fox\n---\nReviews.\n";
	for (const TeamAsset& t : team.assets)
		if (t.kind == a.kind && t.name == a.name) a.version = t.version;
	CallResult push = core.call("teamPush", Json::object({ { "assets", Json::array({ asset_to_json(a) }) } }));
	CHECK(push.ok);
	if (!push.ok) std::fprintf(stderr, "e2e push: %s %s\n", push.status.c_str(), push.message.c_str());
	// a stale base version: refused, nothing written
	TeamAsset stale = a;
	stale.version = 1000;
	stale.content += "changed\n";
	CallResult conflict = core.call("teamPush", Json::object({ { "assets", Json::array({ asset_to_json(stale) }) } }));
	CHECK(!conflict.ok && conflict.status == "FAILED_PRECONDITION");
	CallResult pull = core.call("teamPull", Json::object());
	CHECK(pull.ok);
	const LocalPaths local = LocalPaths::in(dir / "e2e-member");
	SyncState state;
	const ApplyReport report = apply_pulled(local, parse_assets(pull.result["assets"]), state, now * 1000);
	CHECK(report.added >= 1);
	CHECK(read(local.teammates_dir / "e2e-revi.md") == a.content);
	core.sign_out();
	CHECK(!core.signed_in());
}

// ------------------------------------------------------------------ devices

void test_device(const fs::path& dir) {
	// the machine id per OS, from fakes (never the real one here)
	MachineIdSource src;
	src.mac_platform_uuid = [] { return std::string("  4C4C4544-0042-3510-8051-B7C04F565431\n"); };
	src.windows_machine_guid = [] { return std::string("{4c4c4544-0042-3510-8051-b7c04f565431}"); };
	std::map<std::string, std::string> fake_files;
	src.read_file = [&fake_files](const fs::path& file, std::string& out) {
		const auto it = fake_files.find(file.generic_string());
		if (it == fake_files.end()) return false;
		out = it->second;
		return true;
	};
	const std::string id = "4c4c4544-0042-3510-8051-b7c04f565431";
	CHECK(machine_id(HostOs::MacOS, src) == id);
	CHECK(machine_id(HostOs::Windows, src) == id); // braces and case do not matter
	CHECK(machine_id(HostOs::Linux, src).empty());  // neither file
	fake_files["/var/lib/dbus/machine-id"] = "0123456789abcdef0123456789abcdef\n";
	CHECK(machine_id(HostOs::Linux, src) == "0123456789abcdef0123456789abcdef"); // the D-Bus copy
	fake_files["/etc/machine-id"] = "fedcba9876543210fedcba9876543210\n";
	CHECK(machine_id(HostOs::Linux, src) == "fedcba9876543210fedcba9876543210"); // /etc/machine-id first
	fake_files["/etc/machine-id"] = "uninitialized\n";                         // systemd's first boot
	CHECK(machine_id(HostOs::Linux, src) == "0123456789abcdef0123456789abcdef");
	CHECK(normalize_machine_id("00000000-0000-0000-0000-000000000000").empty());
	CHECK(normalize_machine_id("").empty() && normalize_machine_id("abc").empty() && normalize_machine_id("not-hex-at-all!").empty());
	// the hash: SHA-256 of the documented salt and the id (the same as `printf 'odin-device-id-v1:<id>' | shasum -a 256`)
	CHECK(kDeviceSalt == "odin-device-id-v1:");
	CHECK(device_hash_of(id) == "2f5d8acdd2380d18f3d6f2097ea8b5bbacb3138ac013d23bcb35ef0f4b9a3765");
	CHECK(device_hash(HostOs::MacOS, src, kInstall) == device_hash_of(id));
	CHECK(device_hash(HostOs::MacOS, src, kInstall).find(id) == std::string::npos);
	// no machine id: the install id stands in
	MachineIdSource none;
	CHECK(device_hash(HostOs::MacOS, none, kInstall) == "52785514e903deaed913d90663e20ad8028271aa0e56f28f10c6f7a2e36555bb");
	CHECK(device_hash(HostOs::Windows, none, kInstall) == device_hash(HostOs::Linux, none, kInstall));
	// this computer, for real: a hash (never the id), lowercase hex
	const std::string here = device_hash(host_os(), system_machine_id_source(), kInstall);
	CHECK(here.size() == 64 && here.find_first_not_of("0123456789abcdef") == std::string::npos);
	CHECK(!os_id(host_os()).empty() && !host_arch().empty());

	// the name
	CHECK(clean_device_name("  Dana's\tMacBook\n Pro  ") == "Dana's MacBook Pro");
	CHECK(clean_device_name(std::string(100, 'x')).size() == 64);
	CHECK(clean_device_name(std::string(70, 'x') + "\xC3\xA9").size() == 64);
	const std::string accents = std::string(63, 'x') + "\xC3\xA9\xC3\xA9";
	CHECK(clean_device_name(accents) == std::string(63, 'x') + "\xC3\xA9"); // never half a character
	CHECK(!default_device_name().empty() && default_device_name().find('.') == std::string::npos);
	const fs::path file = dir / "device" / "device.json";
	CHECK(load_device_name(file).empty());
	CHECK(save_device_name(file, " Studio\nMac "));
	CHECK(load_device_name(file) == "Studio Mac");
	const DeviceInfo info{ here, "Studio Mac", "macos", "arm64", "v1.5.0" };
	CHECK(info.to_json()["hash"].as_string() == here && info.to_json()["name"].as_string() == "Studio Mac" && info.to_json().size() == 5);

	// the list from Odin Cloud, and how it reads
	const auto j = Json::parse(R"({"limit":3,"active":2,"enforced":true,"devices":[
		{"hash":"aa","name":"Mac","os":"macos","version":"v1.5.0","lastSeen":1800000000000,"firstSeen":1790000000000,"current":true,"active":true,"lastIpCountry":"BR"},
		{"hash":"bb","name":"PC","os":"windows","version":"v1.4.2","lastSeen":1799989200000,"active":true},
		{"hash":"cc","name":"Old","os":"linux","lastSeen":1790000000000,"revoked":true,"active":false},
		{"name":"no hash"}]})");
	const DeviceList list = parse_device_list(*j);
	CHECK(list.known && list.limit == 3 && list.active == 2 && list.enforced && list.devices.size() == 3);
	CHECK(list.devices[0].current && list.devices[0].last_seen == 1800000000 && list.devices[0].country == "BR");
	CHECK(list.devices[2].revoked && !list.devices[2].active);
	CHECK(device_count_text(list) == "2 of 3 devices");
	DeviceList free_list = list;
	free_list.enforced = false;
	CHECK(device_count_text(free_list) == "2 devices");
	free_list.active = 1;
	CHECK(device_count_text(free_list) == "1 device");
	CHECK(device_detail(list.devices[0], kNow) == "macOS \xC2\xB7 v1.5.0 \xC2\xB7 in use now \xC2\xB7 BR");
	CHECK(device_detail(list.devices[1], kNow) == "Windows \xC2\xB7 v1.4.2 \xC2\xB7 last seen 3 h ago");
	CHECK(os_label("linux") == "Linux" && os_label("") == "Unknown OS");
	CHECK(ago_text(0, kNow) == "never" && ago_text(kNow - 30, kNow) == "just now" && ago_text(kNow - 600, kNow) == "10 min ago");
	CHECK(ago_text(kNow - 86400, kNow) == "1 day ago" && ago_text(kNow - 5 * 86400, kNow) == "5 days ago");
	CHECK(!parse_device_list(Json()).known);
}

// the license bound to a device, the refusals and the kill switch as the editor sees them
void test_device_license(const fs::path& dir) {
	Signer key;
	const std::string mine(64, 'a'), other(64, 'b');
	Json p = payload();
	p.set("deviceHash", mine);
	p.set("status", "ok");
	p.set("statusMessage", "");
	const std::string token = key.sign(p);
	CHECK(verify_license(token, key.pub(), kInstall, kNow, mine).check == LicenseCheck::Valid);
	CHECK(verify_license(token, key.pub(), kInstall, kNow, other).check == LicenseCheck::WrongDevice); // copied to another computer
	CHECK(verify_license(token, key.pub(), kInstall, kNow).license.device_hash == mine);
	CHECK(check_name(LicenseCheck::WrongDevice) == "another computer");
	// a license without a device (an older backend) does not pass on a device-bound editor
	CHECK(verify_license(key.sign(payload()), key.pub(), kInstall, kNow, mine).check == LicenseCheck::WrongDevice);

	const fs::path file = dir / "device-license.json";
	auto state = [&](const std::string& tok, const std::string& refusal, int64_t now = kNow) {
		save_license_cache(file, { tok, kNow - 60, false, "u1", refusal });
		return evaluate(load_license_cache(file), key.pub(), kInstall, "u1", now, mine);
	};
	LicenseState s = state(token, "");
	CHECK(s.entitlement == Entitlement::Active && s.notice == Notice::None && s.allows("team_workspace"));
	CHECK(load_license_cache(file)->refusal.empty());
	// another computer's license: ignored
	CHECK(evaluate(load_license_cache(file), key.pub(), kInstall, "u1", kNow, other).entitlement == Entitlement::Invalid);
	// revoked from another device: still on until exp + grace, with the banner; then off
	s = state(token, "device_revoked");
	CHECK(s.entitlement == Entitlement::Active && s.notice == Notice::DeviceRevoked && s.allows("team_workspace"));
	CHECK(s.message.find("sign in again") != std::string::npos);
	CHECK(load_license_cache(file)->refusal == "device_revoked");
	s = state(token, "device_revoked", kNow + 15 * 86400);
	CHECK(s.entitlement == Entitlement::Grace && s.notice == Notice::DeviceRevoked && s.allows("team_workspace"));
	s = state(token, "device_revoked", kNow + 18 * 86400);
	CHECK(s.entitlement == Entitlement::Expired && s.notice == Notice::DeviceRevoked && !s.allows("team_workspace"));
	CHECK(s.message.find("off here") != std::string::npos);
	// blocked by an operator: off now
	s = state(token, "device_blocked");
	CHECK(s.entitlement == Entitlement::Blocked && s.notice == Notice::DeviceBlocked && !s.allows("team_workspace"));
	// the device limit on a new computer (no license yet)
	s = state("", "device_limit");
	CHECK(s.entitlement == Entitlement::None && s.notice == Notice::DeviceLimit && s.message.find("Device limit reached") == 0);
	CHECK(needs_refresh(load_license_cache(file), s, kNow));
	// the kill switch: a signed status, no features, its message
	Json k = p;
	k.set("features", Json::array());
	k.set("status", "version_unsupported");
	k.set("statusMessage", "Odin 1.4.0 has a bug: update.");
	s = state(key.sign(k), "");
	CHECK(s.entitlement == Entitlement::Active && s.notice == Notice::VersionUnsupported && !s.allows("team_workspace"));
	CHECK(s.message == "Odin 1.4.0 has a bug: update.");
	CHECK(needs_refresh(load_license_cache(file), s, kNow)); // asked again: the update shows up
	// a status that says no, even with features left in: nothing allowed
	k.set("features", Json::array({ Json("team_workspace") }));
	CHECK(!state(key.sign(k), "").allows("team_workspace"));
	k.set("statusMessage", "");
	CHECK(state(key.sign(k), "").message.find("no longer supported") != std::string::npos);
	CHECK(notice_name(Notice::DeviceLimit) == "device limit");
}

// the account core with devices: the device sent (a hash, never the id), the limit, revoke, retry
void test_core_devices(const fs::path& dir) {
	auto cloud = std::make_shared<FakeCloud>();
	CloudConfig config;
	config.api_key = "k";
	config.functions_url = "https://f";
	config.identity_url = "https://id";
	config.securetoken_url = "https://st";
	config.public_key = cloud->key.pub();
	const AccountPaths paths = AccountPaths::in(dir / "core-devices");
	AccountCore core(FirebaseApi(config, [cloud](const HttpRequest& r) { return (*cloud)(r); }), std::make_unique<MemoryStore>(), paths, [cloud] { return cloud->now; });
	CHECK(paths.device_file == dir / "core-devices" / "device.json");
	// without a machine id the install id's hash stands in
	CHECK(core.device().hash == device_hash_of("install:" + core.install_id()));
	const std::string mine = device_hash_of("4c4c4544-0042-3510-8051-b7c04f565431");
	core.set_device({ mine, "Studio Mac", "macos", "arm64", "v1.5.0" });
	CHECK(core.device().hash == mine && core.device().name == "Studio Mac");

	std::string error;
	AuthResult ok = core.api().sign_in_password("a@b.c", "pw", kNow);
	CHECK(core.adopt(ok.session, error));
	// the 4th device: refused with the account's devices, no license here
	cloud->device_refusal = "device_limit";
	LicenseState s = core.refresh_license(true, error);
	CHECK(s.notice == Notice::DeviceLimit && s.entitlement == Entitlement::None && error.find("Device limit") == 0);
	const Json& sent = cloud->last_license_request;
	CHECK(sent["device"]["hash"].as_string() == mine && sent["device"]["name"].as_string() == "Studio Mac" && sent["device"]["os"].as_string() == "macos");
	CHECK(sent["device"]["version"].as_string() == "v1.5.0" && sent["installId"].as_string() == core.install_id());
	CHECK(sent["reactivate"].as_bool()); // a sign-in just happened here
	CHECK(sent.dump().find("4c4c4544") == std::string::npos); // the raw id never goes out
	DeviceList limit = core.device_limit();
	CHECK(limit.devices.size() == 3 && limit.limit == 3 && limit.enforced && limit.devices[0].name == "Computer b");
	CHECK(core.license().notice == Notice::DeviceLimit); // remembered across a restart (license.json)
	// sign one out, then the license for this computer
	DeviceList after;
	error.clear();
	CHECK(core.revoke_device(std::string(64, 'b'), after, error) && error.empty());
	CHECK(cloud->revokes == 1 && after.devices[0].revoked && after.active == 2);
	CHECK(core.device_limit().devices.size() == 2);
	s = core.refresh_license(true, error);
	CHECK(s.entitlement == Entitlement::Active && s.notice == Notice::None && s.allows("team_workspace"));
	CHECK(s.verified.license.device_hash == mine);
	CHECK(core.device_limit().devices.empty());
	CHECK(cloud->last_license_request["reactivate"].as_bool()); // the first license since the sign-in
	// listDevices
	DeviceList listed;
	CHECK(core.list_devices(listed, error) && listed.devices.size() == 3 && listed.enforced);
	// this computer signed out from another one: the license stays until it runs out, with the notice
	cloud->device_refusal = "device_revoked";
	error.clear();
	s = core.refresh_license(true, error);
	CHECK(!cloud->last_license_request.has("reactivate")); // only until a license came after the sign-in
	CHECK(s.entitlement == Entitlement::Active && s.notice == Notice::DeviceRevoked && s.allows("team_workspace") && !error.empty());
	cloud->now = kNow + 18 * 86400;
	CHECK(core.license().entitlement == Entitlement::Expired && !core.license().allows("team_workspace"));
	cloud->now = kNow;
	// blocked by an operator: off now
	cloud->device_refusal = "device_blocked";
	s = core.refresh_license(true, error);
	CHECK(s.entitlement == Entitlement::Blocked && s.notice == Notice::DeviceBlocked && !s.allows("team_workspace"));
	// the kill switch: the signed status replaces the license (premium off now, the message)
	cloud->device_refusal = "version_unsupported";
	error.clear();
	s = core.refresh_license(true, error);
	CHECK(s.notice == Notice::VersionUnsupported && !s.allows("team_workspace") && s.message == "Odin 1.4.0 has a bug: update." && error == s.message);
	// back to normal
	cloud->device_refusal.clear();
	s = core.refresh_license(true, error);
	CHECK(s.entitlement == Entitlement::Active && s.notice == Notice::None && s.allows("team_workspace"));
	// another computer's id: the cached license does not pass there
	core.set_device({ std::string(64, 'f'), "Other", "linux", "x64", "v1.5.0" });
	CHECK(core.license().entitlement == Entitlement::Invalid);
	core.sign_out();
	CHECK(core.device_limit().devices.empty());
}

} // namespace

// the toolbar's avatar and the Account drawer (account_view): initials and color, the status dot,
// the plan, the premium features from the license's features, the avatar's cache
void test_view(const fs::path& dir) {
	// initials: the profile's name, else the e-mail's local part
	Session s;
	s.uid = "uid-123";
	s.email = "ana.lima@acme.dev";
	CHECK(profile_initials(s) == "AL");
	CHECK(display_name(s) == "ana.lima");
	s.display_name = "Dana Reyes";
	CHECK(profile_initials(s) == "DR");
	CHECK(display_name(s) == "Dana Reyes");
	s.display_name = "\xC3\x89lise Martin"; // a multi-byte first letter stays whole
	CHECK(profile_initials(s) == "\xC3\x89M");
	Session empty;
	CHECK(profile_initials(empty) == "?");
	CHECK(display_name(empty) == "Signed in");
	// the color: deterministic, from the uid (not the name: renaming keeps the color)
	Session same = s;
	same.display_name = "Someone Else";
	CHECK(profile_color(s) == profile_color(same));
	Session other = s;
	other.uid = "uid-456";
	bool differs = false;
	for (int i = 0; i < 20 && !differs; ++i) {
		other.uid = "uid-" + std::to_string(1000 + i);
		differs = profile_color(other) != profile_color(s);
	}
	CHECK(differs);
	CHECK(profile_color(s) <= 0xFFFFFF);
	CHECK(provider_label("google.com") == "Google" && provider_label("github.com") == "GitHub" && provider_label("emailLink") == "E-mail link");
	CHECK(avatar_tooltip(true, s, Plan::Team) == "\xC3\x89lise Martin \xC2\xB7 ana.lima@acme.dev \xC2\xB7 Team");
	CHECK(avatar_tooltip(false, s, Plan::Free).starts_with("Account: not signed in"));

	// the status dot
	auto state = [](Entitlement e, int64_t exp, std::vector<std::string> features = {}, std::string plan = "free") {
		LicenseState l;
		l.entitlement = e;
		l.verified.license.expires_at = exp;
		l.verified.license.features = std::move(features);
		l.verified.license.plan = std::move(plan);
		return l;
	};
	const int64_t day = 86400;
	CHECK(status_dot(false, state(Entitlement::Active, kNow + 10 * day), kNow, false) == StatusDot::None);
	CHECK(status_dot(true, state(Entitlement::Active, kNow + 10 * day), kNow, false) == StatusDot::Green);
	CHECK(status_dot(true, state(Entitlement::Active, kNow + 10 * day), kNow, true) == StatusDot::Amber);     // offline revalidation pending
	CHECK(status_dot(true, state(Entitlement::Active, kNow + 2 * day), kNow, false) == StatusDot::Amber);     // expiring < 3 days
	CHECK(status_dot(true, state(Entitlement::Active, kNow + 3 * day + 60), kNow, false) == StatusDot::Green);
	CHECK(status_dot(true, state(Entitlement::Grace, kNow - day), kNow, false) == StatusDot::Amber);
	CHECK(status_dot(true, state(Entitlement::None, 0), kNow, false) == StatusDot::Amber);                    // not obtained yet
	CHECK(status_dot(true, state(Entitlement::Expired, kNow - 5 * day), kNow, false) == StatusDot::Red);
	CHECK(status_dot(true, state(Entitlement::Blocked, kNow + 10 * day), kNow, false) == StatusDot::Red);
	CHECK(status_dot(true, state(Entitlement::Invalid, 0), kNow, false) == StatusDot::Red);
	CHECK(dot_name(StatusDot::Amber) == "amber");
	CHECK(status_text(true, state(Entitlement::Active, kNow + 10 * day), kNow, false) == "Active");
	CHECK(status_text(true, state(Entitlement::Active, kNow + 2 * day + 10), kNow, false) == "Active \xC2\xB7 expires in 2 days");
	CHECK(status_text(true, state(Entitlement::Blocked, 0), kNow, false) == "Blocked");
	CHECK(status_text(false, state(Entitlement::None, 0), kNow, false) == "Signed out");
	// what Odin Cloud said about this device
	auto noticed = [&](Entitlement e, Notice n, int64_t exp, std::vector<std::string> features = { "team_workspace" }) {
		LicenseState l = state(e, exp, std::move(features), "team");
		l.notice = n;
		return l;
	};
	CHECK(status_dot(true, noticed(Entitlement::None, Notice::DeviceLimit, 0), kNow, false) == StatusDot::Red);
	CHECK(status_dot(true, noticed(Entitlement::Active, Notice::DeviceLimit, kNow + 10 * day), kNow, false) == StatusDot::Amber);
	CHECK(status_dot(true, noticed(Entitlement::Active, Notice::DeviceRevoked, kNow + 10 * day), kNow, false) == StatusDot::Amber);
	CHECK(status_dot(true, noticed(Entitlement::Expired, Notice::DeviceRevoked, kNow - 9 * day), kNow, false) == StatusDot::Red);
	CHECK(status_dot(true, noticed(Entitlement::Active, Notice::VersionUnsupported, kNow + 10 * day), kNow, false) == StatusDot::Red);
	CHECK(status_dot(true, noticed(Entitlement::Blocked, Notice::DeviceBlocked, 0), kNow, false) == StatusDot::Red);
	CHECK(status_text(true, noticed(Entitlement::None, Notice::DeviceLimit, 0), kNow, false) == "Device limit reached");
	CHECK(status_text(true, noticed(Entitlement::Active, Notice::DeviceRevoked, kNow + 2 * day), kNow, false) == "Signed out from another device \xC2\xB7 on for 5 days");
	CHECK(status_text(true, noticed(Entitlement::Expired, Notice::DeviceRevoked, kNow - 9 * day), kNow, false) == "Signed out from another device");
	CHECK(status_text(true, noticed(Entitlement::Active, Notice::VersionUnsupported, kNow + day), kNow, false).find("update Odin") != std::string::npos);
	CHECK(status_text(true, noticed(Entitlement::Blocked, Notice::DeviceBlocked, 0), kNow, false) == "This computer is blocked");
	CHECK(plan_of(noticed(Entitlement::Blocked, Notice::DeviceBlocked, kNow + day)) == Plan::Free);
	{
		LicenseState killed = noticed(Entitlement::Active, Notice::VersionUnsupported, kNow + day, {});
		killed.verified.license.status = "version_unsupported";
		CHECK(plan_of(killed) == Plan::Team); // the plan is still the account's, the features are not
	}

	// the plan: only a usable license gives one
	CHECK(plan_of(state(Entitlement::Active, kNow + day, {}, "team")) == Plan::Team);
	CHECK(plan_of(state(Entitlement::Grace, kNow - day, {}, "pro")) == Plan::Pro);
	CHECK(plan_of(state(Entitlement::Expired, kNow - 9 * day, {}, "team")) == Plan::Free);
	CHECK(plan_of(state(Entitlement::Blocked, kNow + day, {}, "team")) == Plan::Free);
	CHECK(plan_label(Plan::Team) == "Team");

	// the premium features: checked from the license's features, the roadmap marked "coming soon"
	auto find = [](const std::vector<FeatureRow>& rows, std::string_view id) -> const FeatureRow* {
		for (const FeatureRow& r : rows)
			if (r.id == id) return &r;
		return nullptr;
	};
	const auto team_rows = feature_rows(true, state(Entitlement::Active, kNow + day, { "team_workspace" }, "team"));
	CHECK(team_rows.size() == 6);
	const FeatureRow* tw = find(team_rows, "team_workspace");
	CHECK(tw && tw->included && !tw->coming_soon && tw->plans == "Team");
	for (const char* soon : { "shared_policies", "audit_log", "cost_dashboard", "cloud_routines", "settings_sync" }) {
		const FeatureRow* r = find(team_rows, soon);
		CHECK(r && r->coming_soon && !r->included);
	}
	CHECK(find(team_rows, "settings_sync")->plans == "Pro \xC2\xB7 Team");
	// a feature the backend turns on later is checked without a new editor
	CHECK(find(feature_rows(true, state(Entitlement::Active, kNow + day, { "team_workspace", "audit_log" }, "team")), "audit_log")->included);
	// free, signed out, blocked, expired: everything locked
	CHECK(!find(feature_rows(true, state(Entitlement::Active, kNow + day, {}, "free")), "team_workspace")->included);
	CHECK(!find(feature_rows(false, state(Entitlement::Active, kNow + day, { "team_workspace" }, "team")), "team_workspace")->included);
	CHECK(!find(feature_rows(true, state(Entitlement::Blocked, kNow + day, { "team_workspace" }, "team")), "team_workspace")->included);
	CHECK(!find(feature_rows(true, state(Entitlement::Expired, kNow - 9 * day, { "team_workspace" }, "team")), "team_workspace")->included);
	CHECK(find(feature_rows(true, state(Entitlement::Grace, kNow - day, { "team_workspace" }, "team")), "team_workspace")->included);

	// the avatar's cache: one file per address, refreshed at most daily
	const std::string name = avatar_cache_name("https://lh3.googleusercontent.com/a/abc=s96-c");
	CHECK(name.size() == 36 && name.ends_with(".png") && name == avatar_cache_name("https://lh3.googleusercontent.com/a/abc=s96-c"));
	CHECK(name != avatar_cache_name("https://avatars.githubusercontent.com/u/1?v=4"));
	CHECK(avatar_cache_fresh(kNow - 3600, kNow));
	CHECK(!avatar_cache_fresh(kNow - 86400, kNow));
	CHECK(!avatar_cache_fresh(0, kNow));
	CHECK(short_id("abcdefghijklmnop") == "abcdefgh\xE2\x80\xA6" && short_id("abc") == "abc");

	// the license's last check comes from the cache; the profile picture is kept with the account
	Signer key;
	const fs::path file = dir / "view-license.json";
	CHECK(save_license_cache(file, { key.sign(payload()), kNow - 7200, false, "u1" }));
	CHECK(evaluate(load_license_cache(file), key.pub(), kInstall, "u1", kNow).fetched_at == kNow - 7200);
	// a picture's download follows redirects and is capped
	HttpRequest r;
	r.url = "https://example.com/a.png";
	r.follow_redirects = true;
	r.max_bytes = 1024;
	const std::string config = curl_config(r);
	CHECK(config.find("location\n") != std::string::npos && config.find("max-filesize = 1024\n") != std::string::npos);
	CHECK(curl_config(HttpRequest{}).find("location") == std::string::npos);
	// the upgrade link: odin-cloud.json's, else a placeholder
	CHECK(parse_cloud_config(R"({"projectId":"p","upgradeUrl":"https://x.dev/buy"})", false).upgrade_url == "https://x.dev/buy");
	CHECK(parse_cloud_config(R"({"projectId":"p"})", false).upgrade_url == kUpgradeUrlPlaceholder);
}

int main() {
	const fs::path dir = fs::temp_directory_path() / ("odin_account_tests_" + random_token(6));
	std::error_code error;
	fs::remove_all(dir, error);
	fs::create_directories(dir, error);
	test_crypto();
	test_oauth();
	test_license(dir);
	test_store(dir);
	test_config();
	test_core(dir);
	test_device(dir);
	test_device_license(dir);
	test_core_devices(dir);
	test_team(dir);
	test_view(dir);
	if (const char* mode = std::getenv("ODIN_CLOUD"); mode && std::strcmp(mode, "emulator") == 0) test_emulator(dir);
	fs::remove_all(dir, error);
	std::printf("%d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
