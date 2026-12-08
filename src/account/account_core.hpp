// The account without a window (docs/cloud.md): the session (who is signed in, the refresh token
// in the secure store, the ID token in memory, refreshed before it expires), the license (asked
// for after sign-in and every few days, checked offline, cached), the install id it is bound to,
// and the calls to the backend's functions with a fresh token. Blocking (worker threads),
// thread-safe; the editor's Account module drives it, the tests drive it with fakes.
//
// Signing in is optional: signed out, the editor is the whole free editor, offline.
#pragma once

#include "account/firebase_api.hpp"
#include "account/license.hpp"
#include "account/secure_store.hpp"

#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace ed::account {

namespace fs = std::filesystem;

struct AccountPaths {
	fs::path account_file;    // <config>/account.json: uid, e-mail, provider (no secret)
	fs::path license_file;    // <config>/license.json: the signed license
	fs::path install_id_file; // <config>/install-id: this installation's random id (kept across sign-outs)
	static AccountPaths in(const fs::path& config_dir);
};

constexpr const char* kStoreService = "dev.odin.account";
constexpr const char* kRefreshTokenKey = "refresh-token";

class AccountCore {
public:
	using Clock = std::function<int64_t()>; // Unix seconds
	AccountCore(FirebaseApi api, std::unique_ptr<SecureStore> store, AccountPaths paths, Clock clock = {});

	// The saved session (account.json + the refresh token): no network. true: signed in.
	bool load();
	Session session() const;
	bool signed_in() const;
	std::string store_name() const;
	FirebaseApi& api() { return api_; }
	std::string install_id();

	// A sign-in that worked: kept (refresh token into the secure store), then the license asked for.
	// false (with `error`) when the secure store refused the token.
	bool adopt(const Session& session, std::string& error);
	// Forgets the session, the token and the license (the install id stays).
	void sign_out();

	// a valid ID token (refreshed when it expires within 5 minutes); false: `error` says why and,
	// when the refresh token was refused, the session is gone (signed out)
	bool ensure_token(std::string& error);
	// a callable function with a fresh token (once more after a refresh when it says UNAUTHENTICATED)
	CallResult call(const std::string& name, const Json& data);

	LicenseState license() const;
	// asks issueLicense for a new license (blocked: remembered); `force` false: only when due
	LicenseState refresh_license(bool force, std::string& error);
	bool license_due() const;

private:
	void save_account_locked();
	LicenseState license_locked() const;
	int64_t now() const { return clock_ ? clock_() : default_now(); }
	static int64_t default_now();

	mutable std::mutex mutex_;
	FirebaseApi api_;
	std::unique_ptr<SecureStore> store_;
	AccountPaths paths_;
	Clock clock_;
	Session session_;
	std::string install_id_;
};

} // namespace ed::account
