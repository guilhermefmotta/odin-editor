// Odin Cloud over its REST endpoints (docs/cloud.md): Firebase Auth (Identity Toolkit, Secure
// Token), the callable functions (issueLicense, teamInfo, teamPull, teamPush), and the two OAuth
// providers' token endpoints the desktop sign-in needs (Google's code exchange with PKCE, GitHub's
// device flow). Blocking calls over an HttpFn: worker threads only, fakes in the tests.
//
// What goes out: the e-mail and password typed (to Firebase Auth), the provider's token, the
// install id, and for the Team Workspace the team assets an admin publishes. Never code, prompts
// or files of a project.
#pragma once

#include "account/cloud_config.hpp"
#include "account/http.hpp"
#include "core/json.hpp"

#include <cstdint>
#include <string>

namespace ed::account {

struct Session {
	std::string uid, email, display_name, provider; // provider: "password", "google.com", "github.com", "emailLink"
	std::string photo_url; // the provider's profile picture (Google, GitHub; "" for an e-mail sign-in)
	std::string id_token, refresh_token;
	int64_t id_token_expires_at = 0; // Unix seconds
	bool signed_in() const { return !uid.empty() && !refresh_token.empty(); }
};

struct AuthResult {
	bool ok = false;
	std::string code;    // Firebase's error code ("INVALID_LOGIN_CREDENTIALS", "network")
	std::string message; // for the user
	Session session;
};

struct CallResult {
	bool ok = false;
	int http_status = 0;
	std::string status;  // the callable's status: "PERMISSION_DENIED", "UNAUTHENTICATED"..., "NETWORK"
	std::string message;
	Json details;        // error details ({reason: "blocked"})
	Json result;         // the function's result when ok
	std::string reason() const { return details["reason"].as_string(); }
};

// the user's words for a Firebase Auth error code
std::string auth_error_text(std::string_view code);

class FirebaseApi {
public:
	FirebaseApi(CloudConfig config, HttpFn http) : config_(std::move(config)), http_(std::move(http)) {}
	const CloudConfig& config() const { return config_; }

	AuthResult sign_in_password(const std::string& email, const std::string& password, int64_t now);
	AuthResult sign_up_password(const std::string& email, const std::string& password, int64_t now);
	// an e-mail with a sign-in link; the link leads to `continue_url` with its oobCode
	AuthResult send_email_link(const std::string& email, const std::string& continue_url);
	AuthResult sign_in_email_link(const std::string& email, const std::string& oob_code, int64_t now);
	// a provider's credential -> a Firebase session: "id_token=..&providerId=google.com",
	// "access_token=..&providerId=github.com"
	AuthResult sign_in_idp(const std::string& post_body, int64_t now);
	// a fresh ID token for the refresh token (the session keeps its uid / email)
	AuthResult refresh(const Session& session, int64_t now);

	// a callable function with the user's ID token
	CallResult call(const std::string& name, const Json& data, const std::string& id_token);

	// Google: authorization code + PKCE verifier -> the Google ID token (`message` says why not)
	AuthResult google_exchange(const std::string& code, const std::string& verifier, const std::string& redirect_uri, std::string& id_token);
	// GitHub's device flow
	struct DeviceCode {
		std::string device_code, user_code, verification_uri;
		int interval = 5, expires_in = 900;
	};
	AuthResult github_device_start(DeviceCode& out);
	// "pending" (keep polling), "slow_down", "ok" (access_token set), else an error message
	std::string github_device_poll(const std::string& device_code, std::string& access_token);

private:
	AuthResult identity(const std::string& method, const Json& body, int64_t now);
	AuthResult session_from(const Json& reply, int64_t now);
	CloudConfig config_;
	HttpFn http_;
};

} // namespace ed::account
