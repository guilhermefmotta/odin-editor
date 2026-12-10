#include "account/account_core.hpp"

#include "account/crypto.hpp"
#include "core/files.hpp"

#include <chrono>

namespace ed::account {

AccountPaths AccountPaths::in(const fs::path& config_dir) {
	return { config_dir / "account.json", config_dir / "license.json", config_dir / "install-id", config_dir / "device.json" };
}

int64_t AccountCore::default_now() {
	return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

AccountCore::AccountCore(FirebaseApi api, std::unique_ptr<SecureStore> store, AccountPaths paths, Clock clock)
	: api_(std::move(api)), store_(std::move(store)), paths_(std::move(paths)), clock_(std::move(clock)) {}

bool AccountCore::load() {
	std::lock_guard lock(mutex_);
	session_ = {};
	std::string text;
	if (!files::read(paths_.account_file, text)) return false;
	const auto j = Json::parse(text);
	if (!j || !j->is_object()) return false;
	Session s;
	s.uid = (*j)["uid"].as_string();
	s.email = (*j)["email"].as_string();
	s.display_name = (*j)["displayName"].as_string();
	s.provider = (*j)["provider"].as_string();
	s.photo_url = (*j)["photoUrl"].as_string();
	if (s.uid.empty() || !store_ || !store_->get(kRefreshTokenKey, s.refresh_token) || s.refresh_token.empty()) return false;
	session_ = std::move(s);
	return true;
}

Session AccountCore::session() const {
	std::lock_guard lock(mutex_);
	Session s = session_;
	s.refresh_token.clear(); // never handed out
	return s;
}

bool AccountCore::signed_in() const {
	std::lock_guard lock(mutex_);
	return session_.signed_in();
}

std::string AccountCore::store_name() const { return store_ ? store_->name() : std::string("none"); }

std::string AccountCore::install_id() {
	std::lock_guard lock(mutex_);
	if (!install_id_.empty()) return install_id_;
	std::string text;
	if (files::read(paths_.install_id_file, text)) {
		while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) text.pop_back();
		if (text.size() >= 16 && text.size() <= 128) install_id_ = text;
	}
	if (install_id_.empty()) {
		install_id_ = random_token(24); // 32 characters of [A-Za-z0-9_-]
		std::error_code ec;
		fs::create_directories(paths_.install_id_file.parent_path(), ec);
		files::write(paths_.install_id_file, install_id_ + "\n");
	}
	return install_id_;
}

void AccountCore::save_account_locked() {
	std::error_code ec;
	fs::create_directories(paths_.account_file.parent_path(), ec);
	files::write(paths_.account_file, Json::object({ { "uid", session_.uid }, { "email", session_.email }, { "displayName", session_.display_name },
										   { "provider", session_.provider }, { "photoUrl", session_.photo_url } })
										   .dump());
}

bool AccountCore::adopt(const Session& session, std::string& error) {
	std::lock_guard lock(mutex_);
	if (!store_ || !store_->set(kRefreshTokenKey, session.refresh_token)) {
		error = "The sign-in worked but the token could not be saved in the " + store_name() + ".";
		return false;
	}
	// another account's license goes with the account it was for
	if (session_.uid != session.uid) {
		std::error_code ec;
		fs::remove(paths_.license_file, ec);
	}
	session_ = session;
	fresh_sign_in_ = true;
	device_limit_ = {};
	save_account_locked();
	return true;
}

void AccountCore::sign_out() {
	std::lock_guard lock(mutex_);
	if (store_) store_->erase(kRefreshTokenKey);
	std::error_code ec;
	fs::remove(paths_.account_file, ec);
	fs::remove(paths_.license_file, ec);
	session_ = {};
	fresh_sign_in_ = false;
	device_limit_ = {};
}

bool AccountCore::ensure_token(std::string& error) {
	Session current;
	{
		std::lock_guard lock(mutex_);
		if (!session_.signed_in()) {
			error = "Not signed in.";
			return false;
		}
		if (!session_.id_token.empty() && session_.id_token_expires_at - now() > 300) return true;
		current = session_;
	}
	const AuthResult r = api_.refresh(current, now());
	std::lock_guard lock(mutex_);
	if (!r.ok) {
		error = r.message;
		// the refresh token was refused (revoked, the account deleted / disabled): signed out
		if (r.code != "network" && !r.code.starts_with("http_5")) {
			if (store_) store_->erase(kRefreshTokenKey);
			std::error_code ec;
			fs::remove(paths_.account_file, ec);
			session_ = {};
		}
		return false;
	}
	if (session_.uid != current.uid) return false; // signed out meanwhile
	const bool rotated = r.session.refresh_token != session_.refresh_token;
	session_.id_token = r.session.id_token;
	session_.id_token_expires_at = r.session.id_token_expires_at;
	if (rotated && store_ && store_->set(kRefreshTokenKey, r.session.refresh_token)) session_.refresh_token = r.session.refresh_token;
	return true;
}

CallResult AccountCore::call(const std::string& name, const Json& data) {
	for (int attempt = 0; attempt < 2; ++attempt) {
		std::string error;
		if (!ensure_token(error)) {
			CallResult r;
			r.status = signed_in() ? "NETWORK" : "UNAUTHENTICATED";
			r.message = error;
			return r;
		}
		std::string token;
		{
			std::lock_guard lock(mutex_);
			token = session_.id_token;
		}
		CallResult r = api_.call(name, data, token);
		if (r.ok || r.status != "UNAUTHENTICATED" || attempt == 1) return r;
		std::lock_guard lock(mutex_);
		session_.id_token.clear(); // refreshed on the next attempt
	}
	return {};
}

void AccountCore::set_device(DeviceInfo device) {
	std::lock_guard lock(mutex_);
	device_ = std::move(device);
}

DeviceInfo AccountCore::device() const {
	const_cast<AccountCore*>(this)->install_id();
	std::lock_guard lock(mutex_);
	return const_cast<AccountCore*>(this)->device_locked();
}

DeviceInfo AccountCore::device_locked() {
	DeviceInfo d = device_;
	if (d.hash.empty() && !install_id_.empty()) d.hash = device_hash_of("install:" + install_id_);
	if (d.name.empty()) d.name = "Computer";
	if (d.os.empty()) d.os = std::string(os_id(host_os()));
	if (d.arch.empty()) d.arch = host_arch();
	if (d.version.empty()) d.version = "dev";
	return d;
}

DeviceList AccountCore::device_limit() const {
	std::lock_guard lock(mutex_);
	return device_limit_;
}

LicenseState AccountCore::license_locked() const {
	const std::string hash = const_cast<AccountCore*>(this)->device_locked().hash;
	return evaluate(load_license_cache(paths_.license_file), api_.config().public_key, install_id_, session_.uid, now(), hash);
}

LicenseState AccountCore::license() const {
	const_cast<AccountCore*>(this)->install_id();
	std::lock_guard lock(mutex_);
	return license_locked();
}

bool AccountCore::license_due() const {
	const_cast<AccountCore*>(this)->install_id();
	std::lock_guard lock(mutex_);
	if (!session_.signed_in()) return false;
	return needs_refresh(load_license_cache(paths_.license_file), license_locked(), now());
}

LicenseState AccountCore::refresh_license(bool force, std::string& error) {
	const std::string install = install_id();
	if (!force && !license_due()) return license();
	DeviceInfo device;
	bool reactivate = false;
	{
		std::lock_guard lock(mutex_);
		device = device_locked();
		reactivate = fresh_sign_in_;
	}
	Json data = Json::object({ { "installId", install }, { "device", device.to_json() } });
	if (reactivate) data.set("reactivate", true);
	const CallResult r = call("issueLicense", data);
	std::string uid;
	{
		std::lock_guard lock(mutex_);
		uid = session_.uid;
	}
	if (uid.empty()) {
		error = r.message.empty() ? "Not signed in." : r.message;
		return license();
	}
	// what was cached stays (a refusal is remembered next to it)
	const auto previous = load_license_cache(paths_.license_file);
	const std::string kept = previous && previous->uid == uid ? previous->token : std::string();
	auto remember = [&](std::string token, std::string refusal) {
		save_license_cache(paths_.license_file, { std::move(token), now(), false, uid, std::move(refusal) });
	};
	const std::string reason = r.reason();
	if (r.ok) {
		const std::string token = r.result["license"].as_string();
		const Verified v = verify_license(token, api_.config().public_key, install, now(), device.hash);
		if (v.check != LicenseCheck::Valid || v.license.uid != uid) {
			// signed by another key than the one built in: an editor too old for the backend's key
			error = "Odin Cloud sent a license this editor cannot verify (" + std::string(check_name(v.check)) + "): update Odin.";
			return license();
		}
		remember(token, "");
		std::lock_guard lock(mutex_);
		fresh_sign_in_ = false;
		device_limit_ = {};
	} else if (r.status == "PERMISSION_DENIED" && reason == "blocked") {
		save_license_cache(paths_.license_file, { "", now(), true, uid, "" });
		error = "This account is blocked.";
	} else if (r.status == "FAILED_PRECONDITION" && reason == "version_unsupported") {
		// the kill switch: a signed license without features says so (premium off now, the banner)
		const std::string token = r.details["license"].as_string();
		const Verified v = verify_license(token, api_.config().public_key, install, now(), device.hash);
		if (v.check == LicenseCheck::Valid && v.license.uid == uid && v.license.status != "ok") remember(token, "");
		error = r.message.empty() ? "This version of Odin is no longer supported for premium features: update Odin." : r.message;
	} else if (r.status == "FAILED_PRECONDITION" && reason == "device_limit") {
		DeviceList list = parse_device_list(r.details);
		if (list.limit <= 0) list.limit = r.details["limit"].as_int(3);
		list.enforced = true;
		list.active = static_cast<int>(list.devices.size());
		remember(kept, "device_limit");
		std::lock_guard lock(mutex_);
		device_limit_ = std::move(list);
		error = "Device limit reached: sign out another device to use the company features here.";
	} else if (r.status == "PERMISSION_DENIED" && (reason == "device_revoked" || reason == "device_blocked")) {
		remember(kept, reason);
		error = reason == "device_blocked" ? "This computer was blocked by Odin Cloud." : "This computer was signed out of your account from another device.";
	} else {
		error = r.message.empty() ? "The license could not be renewed (" + r.status + ")." : r.message;
	}
	return license();
}

bool AccountCore::list_devices(DeviceList& out, std::string& error) {
	const std::string hash = device().hash;
	const CallResult r = call("listDevices", Json::object({ { "deviceHash", hash } }));
	if (!r.ok) {
		error = r.message.empty() ? "The devices could not be read (" + r.status + ")." : r.message;
		return false;
	}
	out = parse_device_list(r.result);
	return true;
}

bool AccountCore::revoke_device(const std::string& hash, DeviceList& out, std::string& error) {
	const std::string current = device().hash;
	const CallResult r = call("revokeDevice", Json::object({ { "deviceHash", hash }, { "currentHash", current } }));
	if (!r.ok) {
		error = r.message.empty() ? "The device could not be signed out (" + r.status + ")." : r.message;
		return false;
	}
	out = parse_device_list(r.result);
	std::lock_guard lock(mutex_);
	if (device_limit_.known || !device_limit_.devices.empty())
		std::erase_if(device_limit_.devices, [&](const DeviceEntry& d) { return d.hash == hash; });
	return true;
}

} // namespace ed::account
