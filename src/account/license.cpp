#include "account/license.hpp"

#include "account/crypto.hpp"
#include "core/files.hpp"
#include "core/json.hpp"

#include <algorithm>

namespace ed::account {

bool License::has(std::string_view feature) const {
	return std::find(features.begin(), features.end(), feature) != features.end();
}

std::string_view check_name(LicenseCheck check) {
	switch (check) {
	case LicenseCheck::Valid: return "valid";
	case LicenseCheck::Malformed: return "malformed";
	case LicenseCheck::BadSignature: return "bad signature";
	case LicenseCheck::WrongInstall: return "another installation";
	case LicenseCheck::NotYetValid: return "not yet valid";
	case LicenseCheck::Expired: return "expired";
	}
	return "?";
}

std::string_view entitlement_name(Entitlement e) {
	switch (e) {
	case Entitlement::None: return "none";
	case Entitlement::Active: return "active";
	case Entitlement::Grace: return "grace";
	case Entitlement::Expired: return "expired";
	case Entitlement::Blocked: return "blocked";
	case Entitlement::Invalid: return "invalid";
	}
	return "?";
}

std::string decode_public_key(std::string_view base64) {
	while (!base64.empty() && (base64.back() == '\n' || base64.back() == '\r' || base64.back() == ' ')) base64.remove_suffix(1);
	auto raw = base64_decode(base64);
	return raw && raw->size() == 32 ? *raw : std::string();
}

Verified verify_license(std::string_view token, std::string_view public_key, std::string_view install_id, int64_t now) {
	Verified out;
	const size_t dot = token.find('.');
	if (dot == std::string_view::npos || dot == 0 || token.find('.', dot + 1) != std::string_view::npos) return out;
	const std::string_view payload_b64 = token.substr(0, dot);
	const auto payload = base64_decode(payload_b64);
	const auto signature = base64_decode(token.substr(dot + 1));
	if (!payload || !signature) return out;
	if (signature->size() != 64) return out;
	if (!ed25519_verify(public_key, *signature, payload_b64)) {
		out.check = LicenseCheck::BadSignature;
		return out;
	}
	const auto json = Json::parse(*payload);
	if (!json || !json->is_object()) return out;
	const Json& j = *json;
	License& l = out.license;
	l.version = j["v"].as_int();
	l.kid = j["kid"].as_string();
	l.uid = j["uid"].as_string();
	l.email_hash = j["emailHash"].as_string();
	l.plan = j["plan"].as_string_or("free");
	l.team_id = j["teamId"].as_string();
	l.role = j["role"].as_string();
	l.install_id = j["installId"].as_string();
	l.blocked = j["blocked"].as_bool();
	l.issued_at = static_cast<int64_t>(j["iat"].as_number());
	l.expires_at = static_cast<int64_t>(j["exp"].as_number());
	for (const Json& f : j["features"].items())
		if (f.is_string()) l.features.push_back(f.as_string());
	if (l.version != 1 || l.uid.empty() || l.issued_at <= 0 || l.expires_at <= l.issued_at) {
		out.check = LicenseCheck::Malformed;
		return out;
	}
	if (!install_id.empty() && l.install_id != install_id) out.check = LicenseCheck::WrongInstall;
	else if (l.issued_at > now + 600) out.check = LicenseCheck::NotYetValid;
	else if (now >= l.expires_at) out.check = LicenseCheck::Expired;
	else out.check = LicenseCheck::Valid;
	return out;
}

bool LicenseState::allows(std::string_view feature) const {
	return (entitlement == Entitlement::Active || entitlement == Entitlement::Grace) && verified.license.has(feature);
}

std::optional<LicenseCache> load_license_cache(const fs::path& file) {
	std::string text;
	if (!files::read(file, text)) return std::nullopt;
	const auto j = Json::parse(text);
	if (!j || !j->is_object()) return std::nullopt;
	LicenseCache c;
	c.token = (*j)["token"].as_string();
	c.fetched_at = static_cast<int64_t>((*j)["fetchedAt"].as_number());
	c.blocked = (*j)["blocked"].as_bool();
	c.uid = (*j)["uid"].as_string();
	return c;
}

bool save_license_cache(const fs::path& file, const LicenseCache& cache) {
	std::error_code ec;
	fs::create_directories(file.parent_path(), ec);
	const Json j = Json::object({ { "token", cache.token }, { "fetchedAt", static_cast<long long>(cache.fetched_at) }, { "blocked", cache.blocked },
		{ "uid", cache.uid } });
	return files::write(file, j.dump());
}

LicenseState evaluate(const std::optional<LicenseCache>& cache, std::string_view public_key, std::string_view install_id,
	std::string_view signed_in_uid, int64_t now) {
	LicenseState s;
	if (signed_in_uid.empty() || !cache || (!cache->uid.empty() && cache->uid != signed_in_uid)) return s;
	s.fetched_at = cache->fetched_at;
	if (cache->blocked) {
		s.entitlement = Entitlement::Blocked;
		s.message = "This account is blocked: the company features are off. The editor works as usual. Contact your team's admin or support.";
		return s;
	}
	if (cache->token.empty()) return s;
	s.verified = verify_license(cache->token, public_key, install_id, now);
	const License& l = s.verified.license;
	switch (s.verified.check) {
	case LicenseCheck::Valid:
		if (l.uid != signed_in_uid) {
			s.entitlement = Entitlement::Invalid;
			s.message = "The saved license belongs to another account: refresh it.";
		} else if (l.blocked) {
			s.entitlement = Entitlement::Blocked;
			s.message = "This account is blocked: the company features are off. The editor works as usual.";
		} else {
			s.entitlement = Entitlement::Active;
		}
		break;
	case LicenseCheck::Expired:
		if (l.blocked) {
			s.entitlement = Entitlement::Blocked;
			s.message = "This account is blocked: the company features are off.";
		} else if (now < l.expires_at + kLicenseGraceSeconds) {
			s.entitlement = Entitlement::Grace;
			s.message = "Odin Cloud could not be reached to renew the license: the company features stay on for a few more days.";
		} else {
			s.entitlement = Entitlement::Expired;
			s.message = "The license expired (Odin Cloud was not reached for over two weeks): the company features are off until it is renewed.";
		}
		break;
	default:
		s.entitlement = Entitlement::Invalid;
		s.message = std::string("The saved license is not valid (") + std::string(check_name(s.verified.check)) + "): renew it.";
		break;
	}
	return s;
}

bool needs_refresh(const std::optional<LicenseCache>& cache, const LicenseState& state, int64_t now) {
	if (!cache || cache->token.empty()) return true;
	if (state.entitlement != Entitlement::Active) return true; // blocked included: unblocking shows up
	return now - cache->fetched_at >= kLicenseRefreshSeconds || now - state.verified.license.issued_at >= kLicenseRefreshSeconds;
}

} // namespace ed::account
