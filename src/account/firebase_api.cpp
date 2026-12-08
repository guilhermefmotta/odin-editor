#include "account/firebase_api.hpp"

#include "account/oauth.hpp"

#include <cstdlib>

namespace ed::account {

namespace {

int64_t seconds(const Json& v, int64_t fallback) {
	if (v.is_number()) return static_cast<int64_t>(v.as_number());
	if (v.is_string() && !v.as_string().empty()) return std::atoll(v.as_string().c_str());
	return fallback;
}

// "INVALID_PASSWORD : extra words" -> "INVALID_PASSWORD"
std::string code_of(const std::string& message) {
	const size_t cut = message.find_first_of(" :");
	return cut == std::string::npos ? message : message.substr(0, cut);
}

AuthResult network_failure(const HttpResponse& r) {
	AuthResult out;
	out.code = "network";
	out.message = "Odin Cloud could not be reached" + (r.error.empty() ? std::string() : ": " + r.error);
	return out;
}

} // namespace

std::string auth_error_text(std::string_view code) {
	if (code == "INVALID_LOGIN_CREDENTIALS" || code == "INVALID_PASSWORD" || code == "EMAIL_NOT_FOUND")
		return "The e-mail or the password is not right.";
	if (code == "EMAIL_EXISTS") return "An account with this e-mail already exists: sign in instead.";
	if (code == "WEAK_PASSWORD") return "Choose a longer password (at least 8 characters).";
	if (code == "INVALID_EMAIL") return "That is not an e-mail address.";
	if (code == "USER_DISABLED") return "This account was disabled.";
	if (code == "TOO_MANY_ATTEMPTS_TRY_LATER") return "Too many attempts: try again in a few minutes.";
	if (code == "INVALID_OOB_CODE" || code == "EXPIRED_OOB_CODE") return "The sign-in link expired or was already used: ask for a new one.";
	if (code == "OPERATION_NOT_ALLOWED" || code == "PASSWORD_LOGIN_DISABLED")
		return "This way of signing in is not turned on for Odin Cloud.";
	if (code == "TOKEN_EXPIRED" || code == "INVALID_REFRESH_TOKEN" || code == "USER_NOT_FOUND" || code == "INVALID_ID_TOKEN")
		return "The session ended: sign in again.";
	if (code == "INVALID_IDP_RESPONSE") return "The provider's answer was not accepted: try again.";
	if (code == "FEDERATED_USER_ID_ALREADY_LINKED" || code == "need_confirmation")
		return "This e-mail already has an Odin account with another sign-in method: use that one.";
	return "Sign-in failed (" + std::string(code) + ").";
}

AuthResult FirebaseApi::session_from(const Json& j, int64_t now) {
	AuthResult out;
	if (j["needConfirmation"].as_bool()) {
		out.code = "need_confirmation";
		out.message = auth_error_text(out.code);
		return out;
	}
	Session& s = out.session;
	s.uid = j["localId"].as_string();
	s.email = j["email"].as_string();
	s.display_name = j["displayName"].as_string();
	s.provider = j["providerId"].as_string();
	s.photo_url = j["photoUrl"].as_string();
	s.id_token = j["idToken"].as_string();
	s.refresh_token = j["refreshToken"].as_string();
	s.id_token_expires_at = now + seconds(j["expiresIn"], 3600);
	if (s.uid.empty() || s.id_token.empty() || s.refresh_token.empty()) {
		out.code = "bad_reply";
		out.message = "Odin Cloud gave an answer the editor does not understand.";
		return out;
	}
	out.ok = true;
	return out;
}

AuthResult FirebaseApi::identity(const std::string& method, const Json& body, int64_t now) {
	HttpRequest r;
	r.method = "POST";
	r.url = config_.identity_url + "/accounts:" + method + "?key=" + url_encode(config_.api_key);
	r.headers = { { "Content-Type", "application/json" } };
	r.body = body.dump();
	const HttpResponse reply = http_(r);
	if (reply.status == 0) return network_failure(reply);
	const auto j = Json::parse(reply.body);
	if (!reply.ok()) {
		AuthResult out;
		out.code = j ? code_of((*j)["error"]["message"].as_string()) : std::string();
		if (out.code.empty()) out.code = "http_" + std::to_string(reply.status);
		out.message = auth_error_text(out.code);
		return out;
	}
	if (!j) return network_failure(reply);
	if (method == "sendOobCode") {
		AuthResult out;
		out.ok = true;
		return out;
	}
	return session_from(*j, now);
}

AuthResult FirebaseApi::sign_in_password(const std::string& email, const std::string& password, int64_t now) {
	AuthResult r = identity("signInWithPassword", Json::object({ { "email", email }, { "password", password }, { "returnSecureToken", true } }), now);
	if (r.ok && r.session.provider.empty()) r.session.provider = "password";
	return r;
}

AuthResult FirebaseApi::sign_up_password(const std::string& email, const std::string& password, int64_t now) {
	AuthResult r = identity("signUp", Json::object({ { "email", email }, { "password", password }, { "returnSecureToken", true } }), now);
	if (r.ok && r.session.provider.empty()) r.session.provider = "password";
	return r;
}

AuthResult FirebaseApi::send_email_link(const std::string& email, const std::string& continue_url) {
	return identity("sendOobCode",
		Json::object({ { "requestType", "EMAIL_SIGNIN" }, { "email", email }, { "continueUrl", continue_url }, { "canHandleCodeInApp", true } }), 0);
}

AuthResult FirebaseApi::sign_in_email_link(const std::string& email, const std::string& oob_code, int64_t now) {
	AuthResult r = identity("signInWithEmailLink", Json::object({ { "email", email }, { "oobCode", oob_code }, { "returnSecureToken", true } }), now);
	if (r.ok && r.session.provider.empty()) r.session.provider = "emailLink";
	return r;
}

AuthResult FirebaseApi::sign_in_idp(const std::string& post_body, int64_t now) {
	return identity("signInWithIdp",
		Json::object({ { "postBody", post_body }, { "requestUri", "http://localhost" }, { "returnIdpCredential", true }, { "returnSecureToken", true } }),
		now);
}

AuthResult FirebaseApi::refresh(const Session& session, int64_t now) {
	HttpRequest r;
	r.method = "POST";
	r.url = config_.securetoken_url + "/token?key=" + url_encode(config_.api_key);
	r.headers = { { "Content-Type", "application/x-www-form-urlencoded" } };
	r.body = build_query({ { "grant_type", "refresh_token" }, { "refresh_token", session.refresh_token } });
	const HttpResponse reply = http_(r);
	if (reply.status == 0) return network_failure(reply);
	const auto j = Json::parse(reply.body);
	AuthResult out;
	if (!reply.ok() || !j) {
		out.code = j ? code_of((*j)["error"]["message"].as_string()) : "http_" + std::to_string(reply.status);
		if (out.code.empty()) out.code = "http_" + std::to_string(reply.status);
		out.message = auth_error_text(out.code);
		return out;
	}
	out.session = session;
	out.session.id_token = (*j)["id_token"].as_string();
	if (const std::string rt = (*j)["refresh_token"].as_string(); !rt.empty()) out.session.refresh_token = rt;
	if (const std::string uid = (*j)["user_id"].as_string(); !uid.empty()) out.session.uid = uid;
	out.session.id_token_expires_at = now + seconds((*j)["expires_in"], 3600);
	out.ok = !out.session.id_token.empty();
	if (!out.ok) {
		out.code = "bad_reply";
		out.message = "Odin Cloud gave an answer the editor does not understand.";
	}
	return out;
}

CallResult FirebaseApi::call(const std::string& name, const Json& data, const std::string& id_token) {
	HttpRequest r;
	r.method = "POST";
	r.url = config_.function_url(name);
	r.headers = { { "Content-Type", "application/json" }, { "Authorization", "Bearer " + id_token } };
	r.body = Json::object({ { "data", data } }).dump();
	r.timeout_seconds = 60;
	const HttpResponse reply = http_(r);
	CallResult out;
	out.http_status = reply.status;
	if (reply.status == 0) {
		out.status = "NETWORK";
		out.message = "Odin Cloud could not be reached" + (reply.error.empty() ? std::string() : ": " + reply.error);
		return out;
	}
	const auto j = Json::parse(reply.body);
	if (!j || !j->is_object()) {
		out.status = reply.ok() ? "INTERNAL" : "HTTP_" + std::to_string(reply.status);
		out.message = "Odin Cloud gave an answer the editor does not understand (HTTP " + std::to_string(reply.status) + ").";
		return out;
	}
	if (j->has("error")) {
		const Json& e = (*j)["error"];
		out.status = e["status"].as_string_or("UNKNOWN");
		out.message = e["message"].as_string();
		out.details = e["details"];
		return out;
	}
	out.ok = reply.ok();
	out.result = (*j)["result"];
	if (!out.ok) {
		out.status = "HTTP_" + std::to_string(reply.status);
		out.message = "Odin Cloud answered with HTTP " + std::to_string(reply.status) + ".";
	}
	return out;
}

AuthResult FirebaseApi::google_exchange(const std::string& code, const std::string& verifier, const std::string& redirect_uri, std::string& id_token) {
	HttpRequest r;
	r.method = "POST";
	r.url = "https://oauth2.googleapis.com/token";
	r.headers = { { "Content-Type", "application/x-www-form-urlencoded" }, { "Accept", "application/json" } };
	std::map<std::string, std::string> form = { { "grant_type", "authorization_code" }, { "code", code }, { "code_verifier", verifier },
		{ "client_id", config_.google_client_id }, { "redirect_uri", redirect_uri } };
	if (!config_.google_client_secret.empty()) form["client_secret"] = config_.google_client_secret;
	r.body = build_query(form);
	const HttpResponse reply = http_(r);
	if (reply.status == 0) return network_failure(reply);
	const auto j = Json::parse(reply.body);
	AuthResult out;
	id_token = j ? (*j)["id_token"].as_string() : std::string();
	if (!reply.ok() || id_token.empty()) {
		out.code = j ? (*j)["error"].as_string_or("google") : "google";
		out.message = "Google did not accept the sign-in (" + out.code + ").";
		return out;
	}
	out.ok = true;
	return out;
}

AuthResult FirebaseApi::github_device_start(DeviceCode& d) {
	HttpRequest r;
	r.method = "POST";
	r.url = "https://github.com/login/device/code";
	r.headers = { { "Content-Type", "application/x-www-form-urlencoded" }, { "Accept", "application/json" } };
	r.body = build_query({ { "client_id", config_.github_client_id }, { "scope", "read:user user:email" } });
	const HttpResponse reply = http_(r);
	if (reply.status == 0) return network_failure(reply);
	const auto j = Json::parse(reply.body);
	AuthResult out;
	if (!reply.ok() || !j || (*j)["device_code"].as_string().empty()) {
		out.code = j ? (*j)["error"].as_string_or("github") : "github";
		out.message = "GitHub did not start the sign-in (" + out.code + ").";
		return out;
	}
	d.device_code = (*j)["device_code"].as_string();
	d.user_code = (*j)["user_code"].as_string();
	d.verification_uri = (*j)["verification_uri"].as_string_or("https://github.com/login/device");
	d.interval = std::max(1, (*j)["interval"].as_int(5));
	d.expires_in = (*j)["expires_in"].as_int(900);
	out.ok = true;
	return out;
}

std::string FirebaseApi::github_device_poll(const std::string& device_code, std::string& access_token) {
	HttpRequest r;
	r.method = "POST";
	r.url = "https://github.com/login/oauth/access_token";
	r.headers = { { "Content-Type", "application/x-www-form-urlencoded" }, { "Accept", "application/json" } };
	r.body = build_query({ { "client_id", config_.github_client_id }, { "device_code", device_code },
		{ "grant_type", "urn:ietf:params:oauth:grant-type:device_code" } });
	const HttpResponse reply = http_(r);
	if (reply.status == 0) return "pending"; // a network hiccup: the next poll tries again
	const auto j = Json::parse(reply.body);
	if (!j) return "GitHub gave an answer the editor does not understand.";
	if (const std::string token = (*j)["access_token"].as_string(); !token.empty()) {
		access_token = token;
		return "ok";
	}
	const std::string error = (*j)["error"].as_string();
	if (error == "authorization_pending") return "pending";
	if (error == "slow_down") return "slow_down";
	if (error == "expired_token") return "The GitHub code expired: start again.";
	if (error == "access_denied") return "The sign-in was cancelled on GitHub.";
	return "GitHub refused the sign-in (" + error + ").";
}

} // namespace ed::account
