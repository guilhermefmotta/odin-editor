// The Odin account in the editor (docs/cloud.md): optional, for the company features only.
// Settings › Account signs in — Google (browser, authorization code + PKCE, back on
// http://127.0.0.1:<port>), GitHub (the device flow: a code typed on github.com), an e-mail link or
// an e-mail and password — keeps the session (refresh token in the OS secure store), fetches the
// license after sign-in and every few days, and checks it offline. The Team Workspace (Hub ›
// Team) calls the backend through it. Signed out, nothing here touches the network.
#pragma once

#include "account/account_core.hpp"
#include "account/oauth.hpp"
#include "account/team_workspace.hpp"
#include "app/module.hpp"
#include "core/raven.hpp"

#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace ed {

namespace net {
class Listener;
}

class Account : public Module {
public:
	explicit Account(EditorApp& app);
	~Account() override;
	void init() override;
	void shutdown() override;

	enum class Phase { SignedOut, Working, Waiting, SignedIn };
	Phase phase() const { return phase_; }
	// what the Account page says under the buttons ("" nothing)
	const std::string& message() const { return message_; }
	bool message_is_error() const { return message_error_; }
	// GitHub's device flow: the code to type at the address (both "" when not in that flow)
	const std::string& device_code() const { return device_user_code_; }
	const std::string& device_url() const { return device_url_; }
	// an e-mail link was sent and its sign-in is awaited
	bool awaiting_email_link() const { return !pending_email_.empty(); }

	account::Session session() const;
	bool signed_in() const { return phase_ == Phase::SignedIn; }
	const account::LicenseState& license() const { return license_; }
	// the last attempt to renew the license did not reach Odin Cloud (the avatar's amber dot)
	bool license_pending() const { return license_pending_; }
	// a renewal in progress (the drawer's button)
	bool refreshing() const { return refreshing_; }
	bool entitled(std::string_view feature) const { return signed_in() && license_.allows(feature); }
	const account::CloudConfig& cloud() const;
	std::string store_name() const { return core_ ? core_->store_name() : std::string(); }
	std::string install_id() const { return core_ ? core_->install_id() : std::string(); }

	// sign-in
	void sign_in_google();
	void sign_in_github();
	void sign_in_password(const std::string& email, const std::string& password, bool create);
	void send_email_link(const std::string& email);
	// a pasted e-mail sign-in link (when the browser could not reach the editor)
	void complete_email_link(const std::string& link);
	// odin://auth?... (main.cpp forwards it; macOS's URL event)
	void handle_url(const std::string& url);
	void cancel();
	void sign_out();
	void refresh_license();

	// this computer and the account's devices (docs/cloud.md, "Devices")
	std::string device_name() const { return device_name_; }
	// renamed in Settings › Account: kept in <config>/device.json, sent with the next license
	void set_device_name(const std::string& name);
	const account::DeviceList& devices() const { return devices_; }
	bool devices_loading() const { return devices_loading_; }
	const std::string& devices_error() const { return devices_error_; }
	// listDevices (one call; results through on_changed)
	void load_devices();
	// load_devices() once per signed-in account (Settings › Account, when shown)
	void ensure_devices();
	// revokeDevice, then the license again when the device limit was in the way
	void revoke_device(const std::string& hash);
	// the device limit was reached here: the devices to choose from (empty: not reached)
	const account::DeviceList& device_limit() const { return device_limit_; }
	// grows each time a renewal hits the device limit (the dialog opens once per time)
	int device_limit_serial() const { return device_limit_serial_; }
	void dismiss_device_limit();

	// the Team Workspace's calls (results on the UI thread)
	void team_info(std::function<void(account::CallResult, account::TeamInfo)> done);
	void team_pull(std::function<void(account::CallResult, account::ApplyReport)> done);
	void team_push(std::vector<account::TeamAsset> assets, std::function<void(account::CallResult)> done);

	// told on the UI thread whenever the phase, the message or the license changed
	void on_changed(std::function<void()> listener) { listeners_.push_back(std::move(listener)); }

	// tests and screenshots (EDITOR_RUN account:...): account:fake:free / fake:team / fake:grace /
	// fake:blocked put a made-up account in memory (nothing saved, no network); account:fake:out ends it
	void test(const std::string& command);

private:
	void changed();
	void set_message(std::string text, bool error);
	void finish(account::AuthResult result);   // worker -> UI: adopt or report
	void after_sign_in();                       // license, then listeners
	void start_loopback(const std::string& path, int seconds, std::function<void(const account::Callback&)> on_callback);
	void stop_loopback();
	void on_callback(const account::Callback& callback);
	void reload_license();
	void open_browser(const std::string& url);
	void check_license_due();
	void after_license(bool manual); // the device limit, the devices list, after a renewal (UI thread)
	void refresh(bool manual);
	account::DeviceList devices_, device_limit_;
	bool devices_loading_ = false;
	std::string devices_error_, devices_uid_;
	std::string device_name_;
	int device_limit_serial_ = 0;

	std::shared_ptr<account::AccountCore> core_;
	Phase phase_ = Phase::SignedOut;
	std::string message_;
	bool message_error_ = false;
	account::LicenseState license_;
	account::Entitlement last_entitlement_ = account::Entitlement::None;
	bool license_pending_ = false, refreshing_ = false;
	// account:fake:... (screenshots): the made-up session and team, instead of the real ones
	std::optional<account::Session> fake_session_;
	std::optional<account::TeamInfo> fake_team_;
	void fake(const std::string& kind);
	std::vector<std::function<void()>> listeners_;

	// a browser sign-in in progress
	account::Pkce pkce_;
	std::string redirect_uri_;
	std::string pending_email_;
	std::unique_ptr<net::Listener> loopback_;
	std::function<void(const account::Callback&)> loopback_handler_;
	Timer loopback_timeout_, license_timer_;
	std::string device_user_code_, device_url_;
	std::shared_ptr<std::atomic<bool>> cancelled_ = std::make_shared<std::atomic<bool>>(false);
	int64_t last_license_attempt_ = 0;
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace ed
