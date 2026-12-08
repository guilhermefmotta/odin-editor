// Sign-in in the browser (docs/cloud.md, "Sign-in"): the pieces of OAuth 2.0 for native apps
// (RFC 8252) with PKCE (RFC 7636) that do not touch the network — the verifier and its S256
// challenge, the state, the authorization URL, the request the browser sends back to the loopback
// address (http://127.0.0.1:<port>/callback) or to odin://auth, and the code of an e-mail sign-in
// link. Pure code (unit tested).
#pragma once

#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace ed::account {

// application/x-www-form-urlencoded / RFC 3986 percent-encoding (unreserved kept)
std::string url_encode(std::string_view text);
std::string url_decode(std::string_view text); // '+' is a space
// "a=1&b=x%20y" -> {a: 1, b: "x y"} (the first of repeated keys)
std::map<std::string, std::string> parse_query(std::string_view query);
// {a: 1} -> "a=1&..." (sorted by key)
std::string build_query(const std::map<std::string, std::string>& params);

struct Pkce {
	std::string verifier;  // 43..128 characters of [A-Za-z0-9-._~] (here: 64 bytes, Base64url)
	std::string challenge; // Base64url(SHA-256(verifier))
	std::string state;     // checked when the browser comes back (CSRF)
};
Pkce make_pkce();
std::string s256_challenge(std::string_view verifier);
bool valid_verifier(std::string_view verifier);

// The authorization URL of an OAuth provider for the code flow with PKCE.
std::string authorization_url(std::string_view endpoint, std::string_view client_id, std::string_view redirect_uri, std::string_view scope,
	const Pkce& pkce, const std::map<std::string, std::string>& extra = {});

// What came back from the browser: the query of the callback.
struct Callback {
	std::string path;  // "/callback", "/email", "auth" (odin://auth), "auth/email"
	std::map<std::string, std::string> params;
	std::string code() const { return get("code"); }
	std::string state() const { return get("state"); }
	std::string error() const { return get("error"); }
	std::string get(const std::string& key) const {
		const auto it = params.find(key);
		return it == params.end() ? std::string() : it->second;
	}
};

// The first line of an HTTP request on the loopback listener ("GET /callback?code=..&state=.. HTTP/1.1")
// -> the callback; nullopt for another method or a request that is not one
std::optional<Callback> parse_loopback_request(std::string_view request);
// "odin://auth?code=..&state=.." / "odin://auth/email?oobCode=.." -> the callback; nullopt for other links
std::optional<Callback> parse_app_url(std::string_view url, std::string_view scheme = "odin");
// A callback is for this sign-in: the state matches (constant time), no error.
bool callback_matches(const Callback& callback, std::string_view expected_state);

// The one-time code of a Firebase e-mail sign-in link, wherever the link put it: the link itself
// (…/__/auth/action?mode=signIn&oobCode=…), the continue URL (…?oobCode=…), or a link nested in a
// `link=` / `continueUrl=` / `deep_link_id=` parameter. "" when there is none.
std::string email_link_code(std::string_view link);

// The page the loopback listener answers with (the browser tab says the sign-in is done and can
// be closed): a complete HTTP/1.1 response
std::string loopback_response(bool ok, std::string_view message);

} // namespace ed::account
