#include "account/account.hpp"

#include "account/cloud_config.hpp"
#include "app/editor_app.hpp"
#include "app/layout.hpp"
#include "app/settings_modal.hpp"
#include "core/brand.hpp"
#include "core/crash.hpp"
#include "core/files.hpp"
#include "core/log.hpp"
#include "core/process.hpp"
#include "core/toast.hpp"
#include "remote/net.hpp"

#include <chrono>
#include <cstdlib>
#include <format>
#include <thread>

#ifdef __APPLE__
#include <CoreServices/CoreServices.h>
#endif

namespace ed {

using namespace account;

namespace {

int64_t now_seconds() {
	return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// the account module, for macOS's URL event (one editor window per process)
Account* g_account = nullptr;

#ifdef __APPLE__
// odin://auth?... opened while the editor runs: the system sends it as an Apple Event, not argv
OSErr on_get_url(const AppleEvent* event, AppleEvent*, SRefCon) {
	AEDesc desc{};
	if (AEGetParamDesc(event, keyDirectObject, typeUTF8Text, &desc) != noErr) return noErr;
	std::string url(static_cast<size_t>(AEGetDescDataSize(&desc)), '\0');
	AEGetDescData(&desc, url.data(), static_cast<Size>(url.size()));
	AEDisposeDesc(&desc);
	post_ui([url] {
		if (g_account) g_account->handle_url(url);
	});
	return noErr;
}
#endif

} // namespace

Account::Account(EditorApp& app) : Module(app) {}

Account::~Account() {
	*alive_ = false;
	cancelled_->store(true);
	if (g_account == this) g_account = nullptr;
}

account::Session Account::session() const {
	if (fake_session_) return *fake_session_;
	return core_ ? core_->session() : account::Session{};
}

const CloudConfig& Account::cloud() const { return core_ ? core_->api().config() : cloud_config(); }

void Account::init() {
	g_account = this;
	const fs::path dir = files::config_dir();
	core_ = std::make_shared<AccountCore>(FirebaseApi(cloud_config(), curl_http), make_secure_store(kStoreService, dir / "credentials.json"),
		AccountPaths::in(dir));
#ifdef __APPLE__
	// 'GURL' 'GURL': kInternetEventClass / kAEGetURL (Carbon's names)
	AEInstallEventHandler('GURL', 'GURL', NewAEEventHandlerUPP(&on_get_url), 0, false);
#endif
	CommandRegistry& c = app_.commands();
	c.add("account.show", "Account: Sign In / Account Settings...", "", [this] { app_.layout().open_settings(SettingsModal::kAccountSection); });
	c.add("account.sign_out", "Account: Sign Out", "", [this] { sign_out(); });
	c.add("account.refresh_license", "Account: Refresh License", "", [this] { refresh_license(); });

	// the saved session, read off the UI thread (the Keychain / secret-tool can take a moment); no network.
	// This computer too: its id's hash (the id itself never leaves the process), its name, OS, version.
	auto core = core_;
	std::weak_ptr<bool> alive = alive_;
	run_async([this, core, alive, device_file = dir / "device.json"] {
		DeviceInfo device;
		device.hash = device_hash(host_os(), system_machine_id_source(), core->install_id());
		device.name = load_device_name(device_file);
		if (device.name.empty()) device.name = default_device_name();
		device.os = std::string(os_id(host_os()));
		device.arch = host_arch();
		device.version = crash::version();
		const std::string name = device.name;
		core->set_device(std::move(device));
		const bool in = core->load();
		post_ui([this, in, alive, name] {
			if (alive.expired()) return;
			device_name_ = name;
			phase_ = in ? Phase::SignedIn : Phase::SignedOut;
			reload_license();
			changed();
			if (in) check_license_due();
		});
	});
	// a signed-in editor left open renews its license every few days
	license_timer_.start(6 * 3600.0, true, [this] { check_license_due(); });
}

void Account::shutdown() {
	cancelled_->store(true);
	stop_loopback();
	license_timer_.cancel();
}

void Account::changed() {
	for (const auto& l : listeners_) l();
}

void Account::set_message(std::string text, bool error) {
	message_ = std::move(text);
	message_error_ = error;
	changed();
}

void Account::reload_license() {
	if (!core_) return;
	license_ = phase_ == Phase::SignedIn ? core_->license() : LicenseState{};
	const Entitlement now = license_.entitlement;
	// premium features just went off: said once (the editor itself goes on as before)
	if ((last_entitlement_ == Entitlement::Active || last_entitlement_ == Entitlement::Grace) &&
		(now == Entitlement::Expired || now == Entitlement::Blocked) && !license_.message.empty())
		app_.toast().show(Toast::Kind::Error, license_.message, "Account", [this] { app_.layout().open_settings(SettingsModal::kAccountSection); }, 10.0);
	last_entitlement_ = now;
}

void Account::open_browser(const std::string& url) {
#ifdef __APPLE__
	std::vector<std::string> argv = { "open", url };
#elif defined(_WIN32)
	std::vector<std::string> argv = { "rundll32", "url.dll,FileProtocolHandler", url };
#else
	std::vector<std::string> argv = { "xdg-open", url };
#endif
	run_async([argv] { Process::run(argv, files::home()); });
}

void Account::check_license_due() {
	if (phase_ != Phase::SignedIn || !core_) return;
	// at most one automatic attempt an hour (offline, blocked: no hammering)
	const int64_t now = now_seconds();
	if (now - last_license_attempt_ < 3600) return;
	auto core = core_;
	run_async([this, core, alive = std::weak_ptr<bool>(alive_)] {
		if (!core->license_due()) return;
		post_ui([this, alive] {
			if (!alive.expired()) refresh(false);
		});
	});
}

void Account::refresh_license() { refresh(true); }

void Account::refresh(bool manual) {
	if (phase_ != Phase::SignedIn || !core_ || fake_session_ || refreshing_) return;
	last_license_attempt_ = now_seconds();
	refreshing_ = true;
	changed();
	auto core = core_;
	run_async_slow([this, core, manual, alive = std::weak_ptr<bool>(alive_)] {
		std::string error;
		core->refresh_license(true, error);
		const bool still_in = core->signed_in();
		post_ui([this, error, still_in, alive, manual] {
			if (alive.expired()) return;
			refreshing_ = false;
			if (!still_in) phase_ = Phase::SignedOut;
			reload_license();
			after_license(manual);
			// not reached (offline, a 5xx): the license in hand stays, with an amber dot until it is renewed
			license_pending_ = still_in && !error.empty() && license_.entitlement != Entitlement::Blocked && license_.notice == Notice::None;
			if (!error.empty()) set_message(error, true);
			else changed();
		});
	});
}

void Account::finish(AuthResult result) {
	auto core = core_;
	std::weak_ptr<bool> alive = alive_;
	if (!result.ok) {
		post_ui([this, result, alive] {
			if (alive.expired()) return;
			phase_ = core_ && core_->signed_in() ? Phase::SignedIn : Phase::SignedOut;
			device_user_code_.clear();
			device_url_.clear();
			set_message(result.message, true);
		});
		return;
	}
	std::string error;
	const bool kept = core->adopt(result.session, error);
	std::string license_error;
	if (kept) core->refresh_license(true, license_error);
	post_ui([this, kept, error, license_error, email = result.session.email, alive] {
		if (alive.expired()) return;
		fake_session_.reset();
		fake_team_.reset();
		license_pending_ = kept && !license_error.empty();
		device_user_code_.clear();
		device_url_.clear();
		pending_email_.clear();
		stop_loopback();
		phase_ = kept ? Phase::SignedIn : Phase::SignedOut;
		devices_ = {};
		devices_uid_.clear();
		reload_license();
		if (kept) after_license(true);
		if (!kept) set_message(error, true);
		else if (!license_error.empty()) set_message("Signed in as " + email + ". " + license_error, true);
		else set_message("Signed in as " + email + ".", false);
		if (kept) log::info("account: signed in");
	});
}

void Account::start_loopback(const std::string& path, int seconds, std::function<void(const Callback&)> handler) {
	stop_loopback();
	loopback_ = std::make_unique<net::Listener>();
	loopback_handler_ = std::move(handler);
	std::string error;
	std::weak_ptr<bool> alive = alive_;
	const bool ok = loopback_->start(0, [this, alive, path](net::socket_t s) {
		// each connection on its own thread: a browser's speculative connection that sends nothing
		// must not hold the next one
		std::thread([this, alive, s, path] {
			std::string request;
			char buffer[4096];
			while (request.size() < 16384 && request.find("\r\n\r\n") == std::string::npos) {
				const long n = net::recv_some(s, buffer, sizeof(buffer));
				if (n <= 0) break;
				request.append(buffer, static_cast<size_t>(n));
			}
			const auto cb = parse_loopback_request(request);
			if (!cb || cb->path != path) {
				net::send_all(s, "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
				net::close_socket(s);
				return;
			}
			const bool ok = cb->error().empty();
			net::send_all(s, loopback_response(ok, ok ? "You can close this tab and go back to Odin." : "The provider said: " + cb->error() + ". Go back to Odin and try again."));
			net::shutdown_write(s);
			net::close_socket(s);
			post_ui([this, alive, callback = *cb] {
				if (!alive.expired()) this->on_callback(callback);
			});
		}).detach();
	}, error);
	if (!ok) {
		loopback_.reset();
		set_message("The sign-in could not listen on this computer (" + error + ").", true);
		return;
	}
	loopback_timeout_.start(seconds, false, [this] {
		if (phase_ == Phase::Waiting) {
			cancel();
			set_message("The sign-in timed out: start it again.", true);
		}
	});
}

void Account::stop_loopback() {
	loopback_timeout_.cancel();
	if (loopback_) loopback_->stop();
	loopback_.reset();
}

void Account::on_callback(const Callback& cb) {
	if (phase_ != Phase::Waiting || !loopback_handler_) return;
	loopback_handler_(cb);
}

void Account::cancel() {
	cancelled_->store(true);
	cancelled_ = std::make_shared<std::atomic<bool>>(false);
	stop_loopback();
	loopback_handler_ = {};
	device_user_code_.clear();
	device_url_.clear();
	pending_email_.clear();
	phase_ = core_ && core_->signed_in() ? Phase::SignedIn : Phase::SignedOut;
	set_message("", false);
}

void Account::sign_in_google() {
	const CloudConfig& c = cloud();
	if (!c.google()) {
		set_message("Google sign-in is not set up in this build (cloud/odin-cloud.json: google.clientId).", true);
		return;
	}
	pkce_ = make_pkce();
	if (pkce_.verifier.empty()) {
		set_message("No random numbers from the system: cannot sign in safely.", true);
		return;
	}
	start_loopback("/callback", 300, [this](const Callback& cb) {
		if (!callback_matches(cb, pkce_.state) || cb.code().empty()) {
			finish({ false, "state", cb.error().empty() ? "The browser's answer did not match this sign-in: start it again." : "Google said: " + cb.error() });
			return;
		}
		phase_ = Phase::Working;
		set_message("Finishing the sign-in…", false);
		auto core = core_;
		run_async_slow([this, core, code = cb.code(), verifier = pkce_.verifier, redirect = redirect_uri_] {
			std::string id_token;
			AuthResult r = core->api().google_exchange(code, verifier, redirect, id_token);
			if (r.ok) r = core->api().sign_in_idp("id_token=" + url_encode(id_token) + "&providerId=google.com", now_seconds());
			finish(std::move(r));
		});
	});
	if (!loopback_) return;
	redirect_uri_ = std::format("http://127.0.0.1:{}/callback", loopback_->port());
	phase_ = Phase::Waiting;
	set_message("Continue in your browser (Google). Waiting…", false);
	open_browser(authorization_url("https://accounts.google.com/o/oauth2/v2/auth", c.google_client_id, redirect_uri_, "openid email profile", pkce_,
		{ { "prompt", "select_account" } }));
}

void Account::sign_in_github() {
	const CloudConfig& c = cloud();
	if (!c.github()) {
		set_message("GitHub sign-in is not set up in this build (cloud/odin-cloud.json: github.clientId).", true);
		return;
	}
	phase_ = Phase::Working;
	set_message("Asking GitHub for a code…", false);
	auto core = core_;
	auto cancelled = cancelled_;
	std::weak_ptr<bool> alive = alive_;
	// a thread of its own: the device flow waits for minutes
	std::thread([this, core, cancelled, alive] {
		FirebaseApi::DeviceCode d;
		AuthResult r = core->api().github_device_start(d);
		if (!r.ok) {
			finish(std::move(r));
			return;
		}
		post_ui([this, d, alive] {
			if (alive.expired()) return;
			device_user_code_ = d.user_code;
			device_url_ = d.verification_uri;
			phase_ = Phase::Waiting;
			Rclipboard_set_text(d.user_code.c_str());
			set_message("Type the code " + d.user_code + " on GitHub (copied). Waiting…", false);
			open_browser(d.verification_uri);
		});
		int interval = d.interval;
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(d.expires_in);
		while (!cancelled->load() && std::chrono::steady_clock::now() < deadline) {
			for (int i = 0; i < interval * 10 && !cancelled->load(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
			if (cancelled->load()) return;
			std::string token;
			const std::string state = core->api().github_device_poll(d.device_code, token);
			if (state == "pending") continue;
			if (state == "slow_down") {
				interval += 5;
				continue;
			}
			if (state != "ok") {
				finish({ false, "github", state });
				return;
			}
			finish(core->api().sign_in_idp("access_token=" + url_encode(token) + "&providerId=github.com", now_seconds()));
			return;
		}
		if (!cancelled->load()) finish({ false, "github", "The GitHub code expired: start again." });
	}).detach();
}

void Account::sign_in_password(const std::string& email, const std::string& password, bool create) {
	if (!cloud().configured()) {
		set_message("Odin Cloud is not set up in this build (cloud/odin-cloud.json).", true);
		return;
	}
	if (email.find('@') == std::string::npos || password.empty()) {
		set_message("Type your e-mail and a password.", true);
		return;
	}
	phase_ = Phase::Working;
	set_message(create ? "Creating the account…" : "Signing in…", false);
	auto core = core_;
	run_async_slow([this, core, email, password, create] {
		finish(create ? core->api().sign_up_password(email, password, now_seconds()) : core->api().sign_in_password(email, password, now_seconds()));
	});
}

void Account::send_email_link(const std::string& email) {
	if (!cloud().configured()) {
		set_message("Odin Cloud is not set up in this build (cloud/odin-cloud.json).", true);
		return;
	}
	if (email.find('@') == std::string::npos) {
		set_message("Type your e-mail first.", true);
		return;
	}
	// the link leads back here (localhost is an authorized domain of every Firebase project)
	start_loopback("/email", 30 * 60, [this](const Callback& cb) {
		const std::string code = cb.get("oobCode");
		if (code.empty() || pending_email_.empty()) return;
		complete_email_link("http://localhost/email?mode=signIn&oobCode=" + url_encode(code));
	});
	if (!loopback_) return;
	pending_email_ = email;
	phase_ = Phase::Waiting;
	set_message("Sending the link…", false);
	auto core = core_;
	const std::string continue_url = std::format("http://localhost:{}/email", loopback_->port());
	run_async_slow([this, core, email, continue_url, alive = std::weak_ptr<bool>(alive_)] {
		const AuthResult r = core->api().send_email_link(email, continue_url);
		post_ui([this, r, email, alive] {
			if (alive.expired()) return;
			if (!r.ok) {
				cancel();
				set_message(r.message, true);
			} else set_message("A sign-in link was sent to " + email + ". Open it on this computer (or paste it below). Waiting…", false);
		});
	});
}

void Account::complete_email_link(const std::string& link) {
	const std::string code = email_link_code(link);
	if (code.empty()) {
		set_message("That is not an Odin sign-in link.", true);
		return;
	}
	if (pending_email_.empty()) {
		set_message("Ask for a sign-in link first (the link works with the e-mail it was sent to).", true);
		return;
	}
	phase_ = Phase::Working;
	set_message("Signing in…", false);
	auto core = core_;
	run_async_slow([this, core, email = pending_email_, code] { finish(core->api().sign_in_email_link(email, code, now_seconds())); });
}

void Account::handle_url(const std::string& url) {
	const auto cb = parse_app_url(url, brand::kUrlScheme);
	if (!cb) return;
	if (!cb->get("oobCode").empty()) {
		complete_email_link(url);
		return;
	}
	if (phase_ == Phase::Waiting && loopback_handler_) loopback_handler_(*cb);
}

void Account::sign_out() {
	cancel();
	auto core = core_;
	run_async([this, core, alive = std::weak_ptr<bool>(alive_)] {
		core->sign_out();
		post_ui([this, alive] {
			if (alive.expired()) return;
			phase_ = Phase::SignedOut;
			last_entitlement_ = Entitlement::None;
			license_pending_ = false;
			fake_session_.reset();
			fake_team_.reset();
			devices_ = {};
			device_limit_ = {};
			devices_uid_.clear();
			devices_error_.clear();
			reload_license();
			set_message("Signed out. The editor works as before; only the company features need an account.", false);
		});
	});
}

void Account::after_license(bool manual) {
	if (!core_ || fake_session_) return;
	if (license_.notice == Notice::DeviceLimit) {
		DeviceList limit = core_->device_limit();
		// the dialog: when the user asked, or the first time it happens (not at every hourly retry)
		const bool fresh = device_limit_.devices.empty();
		if (!limit.devices.empty()) {
			device_limit_ = std::move(limit);
			if (manual || fresh) ++device_limit_serial_;
		}
	} else device_limit_ = {};
	// the devices shown are stale after a renewal (this one's last seen, its name)
	if (!devices_uid_.empty()) load_devices();
}

void Account::dismiss_device_limit() {
	device_limit_ = {};
	changed();
}

void Account::ensure_devices() {
	if (phase_ != Phase::SignedIn) return;
	const std::string uid = session().uid;
	if (uid.empty() || uid == devices_uid_) return;
	devices_uid_ = uid;
	load_devices();
}

void Account::load_devices() {
	if (fake_session_) {
		changed();
		return;
	}
	if (phase_ != Phase::SignedIn || !core_ || devices_loading_) return;
	devices_uid_ = session().uid;
	devices_loading_ = true;
	changed();
	auto core = core_;
	run_async_slow([this, core, alive = std::weak_ptr<bool>(alive_)] {
		DeviceList list;
		std::string error;
		const bool ok = core->list_devices(list, error);
		post_ui([this, ok, list = std::move(list), error, alive] {
			if (alive.expired()) return;
			devices_loading_ = false;
			if (ok) {
				devices_ = list;
				devices_error_.clear();
			} else devices_error_ = error;
			changed();
		});
	});
}

void Account::revoke_device(const std::string& hash) {
	if (fake_session_) {
		// screenshots: the device goes away in memory, the limit lifts
		std::string name;
		for (const DeviceEntry& d : devices_.devices)
			if (d.hash == hash) name = d.name;
		for (const DeviceEntry& d : device_limit_.devices)
			if (d.hash == hash) name = d.name;
		std::erase_if(devices_.devices, [&](const DeviceEntry& d) { return d.hash == hash; });
		devices_.active = static_cast<int>(devices_.devices.size());
		if (!device_limit_.devices.empty()) {
			device_limit_ = {};
			license_.notice = Notice::None;
			license_.message.clear();
			license_.entitlement = Entitlement::Active;
		}
		set_message(name + " was signed out of your account.", false);
		return;
	}
	if (phase_ != Phase::SignedIn || !core_) return;
	auto core = core_;
	run_async_slow([this, core, hash, alive = std::weak_ptr<bool>(alive_)] {
		DeviceList list;
		std::string error;
		const bool ok = core->revoke_device(hash, list, error);
		post_ui([this, ok, list = std::move(list), error, hash, alive] {
			if (alive.expired()) return;
			if (!ok) {
				set_message(error, true);
				return;
			}
			std::string name = "The device";
			for (const DeviceEntry& d : list.devices)
				if (d.hash == hash) name = d.name;
			devices_ = list;
			std::erase_if(device_limit_.devices, [&](const DeviceEntry& d) { return d.hash == hash; });
			// the limit was in the way: this computer's license now
			if (license_.notice == Notice::DeviceLimit) {
				set_message(name + " was signed out of your account. Getting the license for this computer\xE2\x80\xA6", false);
				refresh(true);
			} else set_message(name + " was signed out of your account. Its company features stop at its next license renewal.", false);
		});
	});
}

void Account::set_device_name(const std::string& name) {
	std::string clean = clean_device_name(name);
	if (clean.empty()) clean = default_device_name();
	if (clean == device_name_) return;
	device_name_ = clean;
	if (fake_session_) {
		for (DeviceEntry& d : devices_.devices)
			if (d.current) d.name = clean;
		changed();
		return;
	}
	if (!core_) return;
	auto core = core_;
	run_async([this, core, clean, alive = std::weak_ptr<bool>(alive_)] {
		save_device_name(files::config_dir() / "device.json", clean);
		DeviceInfo d = core->device();
		d.name = clean;
		core->set_device(std::move(d));
		post_ui([this, alive] {
			if (alive.expired()) return;
			// the name goes to Odin Cloud with the next license: now
			if (phase_ == Phase::SignedIn) refresh(false);
			changed();
		});
	});
}

void Account::team_info(std::function<void(CallResult, TeamInfo)> done) {
	if (fake_session_) {
		CallResult r;
		r.ok = fake_team_.has_value();
		r.status = r.ok ? "" : "NOT_FOUND";
		const TeamInfo info = fake_team_.value_or(TeamInfo{});
		post_ui([done, r, info, alive = std::weak_ptr<bool>(alive_)] {
			if (!alive.expired()) done(r, info);
		});
		return;
	}
	auto core = core_;
	run_async_slow([core, done, alive = std::weak_ptr<bool>(alive_)] {
		CallResult r = core->call("teamInfo", Json::object());
		TeamInfo info = r.ok ? parse_team_info(r.result) : TeamInfo{};
		post_ui([done, r, info, alive] {
			if (!alive.expired()) done(r, info);
		});
	});
}

void Account::team_pull(std::function<void(CallResult, ApplyReport)> done) {
	auto core = core_;
	run_async_slow([core, done, alive = std::weak_ptr<bool>(alive_)] {
		const LocalPaths paths = LocalPaths::in(files::config_dir());
		SyncState state = SyncState::load(paths.state_file());
		CallResult r = core->call("teamPull", state.last_pull > 0 ? Json::object({ { "since", static_cast<long long>(state.last_pull) } }) : Json::object());
		ApplyReport report;
		if (r.ok) {
			const std::string team = r.result["teamId"].as_string();
			if (team != state.team_id) state = SyncState{ team, 0, {} }; // another team: everything again
			const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
			report = apply_pulled(paths, parse_assets(r.result["assets"]), state, now_ms);
			state.save(paths.state_file());
		}
		post_ui([done, r, report, alive] {
			if (!alive.expired()) done(r, report);
		});
	});
}

void Account::team_push(std::vector<TeamAsset> assets, std::function<void(CallResult)> done) {
	auto core = core_;
	run_async_slow([core, assets = std::move(assets), done, alive = std::weak_ptr<bool>(alive_)] {
		CallResult r;
		r.ok = true;
		// the backend's limits: 50 assets and 4 MiB a call
		Json pushed = Json::array(), skipped = Json::array();
		for (size_t from = 0; from < assets.size() && r.ok;) {
			Json list = Json::array();
			size_t bytes = 0;
			while (from < assets.size() && list.size() < 50) {
				Json item = asset_to_json(assets[from]);
				const size_t size = item.dump().size();
				if (list.size() > 0 && bytes + size > 3u * 1024 * 1024) break;
				bytes += size;
				list.push(std::move(item));
				++from;
			}
			r = core->call("teamPush", Json::object({ { "assets", std::move(list) } }));
			for (const Json& p : r.result["pushed"].items()) pushed.push(p);
			for (const Json& p : r.result["skipped"].items()) skipped.push(p);
		}
		if (r.ok) r.result = Json::object({ { "pushed", std::move(pushed) }, { "skipped", std::move(skipped) } });
		post_ui([done, r, alive] {
			if (!alive.expired()) done(r);
		});
	});
}

void Account::test(const std::string& command) {
	// account:password:<email>:<password>, account:signout, account:license
	if (command.starts_with("password:")) {
		const std::string rest = command.substr(9);
		const size_t colon = rest.find(':');
		if (colon != std::string::npos) sign_in_password(rest.substr(0, colon), rest.substr(colon + 1), false);
	} else if (command == "signout") sign_out();
	else if (command == "license") refresh_license();
	else if (command.starts_with("fake:")) fake(command.substr(5));
	else if (command == "dump")
		std::fprintf(stderr, "account phase=%d entitlement=%s notice=%s plan=%s team=%s devices=%zu limit=%zu message=\"%s\"\n", static_cast<int>(phase_),
			std::string(entitlement_name(license_.entitlement)).c_str(), std::string(notice_name(license_.notice)).c_str(),
			license_.verified.license.plan.c_str(), license_.verified.license.team_id.c_str(), devices_.devices.size(), device_limit_.devices.size(),
			message_.c_str());
}

void Account::fake(const std::string& kind) {
	// screenshots only (EDITOR_RUN): a made-up account in memory, nothing saved, no network
	if (kind == "out") {
		fake_session_.reset();
		fake_team_.reset();
		devices_ = {};
		device_limit_ = {};
		phase_ = core_ && core_->signed_in() ? Phase::SignedIn : Phase::SignedOut;
		license_pending_ = false;
		reload_license();
		changed();
		return;
	}
	const int64_t now = now_seconds();
	account::Session s;
	s.uid = "fake-" + kind + "-uid";
	// limit / revoked / killed: the team account, with what Odin Cloud said about this device
	const bool teamish = kind == "team" || kind == "limit" || kind == "revoked" || kind == "killed";
	s.email = teamish ? "dana@acme.dev" : "leo.martins@gmail.com";
	s.display_name = teamish ? "Dana Reyes" : "Leo Martins";
	s.provider = teamish ? "google.com" : "github.com";
	if (const char* photo = std::getenv("ODIN_FAKE_PHOTO_URL"); photo && *photo) s.photo_url = photo;
	fake_session_ = s;
	LicenseState l;
	l.entitlement = kind == "grace" ? Entitlement::Grace : kind == "blocked" ? Entitlement::Blocked : Entitlement::Active;
	l.verified.check = LicenseCheck::Valid;
	License& lic = l.verified.license;
	lic.uid = s.uid;
	lic.plan = teamish ? "team" : "free";
	lic.issued_at = now - 2 * 3600;
	lic.expires_at = kind == "grace" ? now - 3600 : now + 14 * 86400 - 2 * 3600;
	lic.install_id = install_id();
	l.fetched_at = now - 2 * 3600;
	if (teamish) {
		lic.team_id = "acme";
		lic.role = "admin";
		lic.features = { "team_workspace" };
		TeamInfo t;
		t.in_team = true;
		t.id = "acme";
		t.name = "Acme Robotics";
		t.plan = "team";
		t.billing_status = "active";
		t.role = "admin";
		t.seats = 10;
		t.seats_used = 6;
		t.entitled = true;
		for (const char* e : { "dana@acme.dev", "leo@acme.dev", "ana.lima@acme.dev", "kenji@acme.dev", "sam.ortiz@acme.dev", "priya@acme.dev" })
			t.members.push_back({ std::string("uid-") + e, e, std::string(e) == "dana@acme.dev" ? "admin" : "member" });
		fake_team_ = t;
	} else fake_team_.reset();
	// the devices: this Mac and a Windows desktop (team: 2 of 3)
	auto entry = [&](const char* hash, const char* name, const char* os, const char* version, int64_t seen, bool current, const char* country) {
		DeviceEntry e;
		e.hash = std::string(64, hash[0]);
		e.name = name;
		e.os = os;
		e.arch = std::string(os) == "macos" ? "arm64" : "x64";
		e.version = version;
		e.first_seen = now - 90 * 86400;
		e.last_seen = seen;
		e.current = current;
		e.country = country;
		return e;
	};
	devices_ = {};
	devices_.known = true;
	devices_.limit = 3;
	devices_.enforced = teamish;
	devices_.devices = { entry("a", device_name_.empty() ? "Dana's MacBook Pro" : device_name_.c_str(), "macos", "v1.5.0", now, true, "BR"),
		entry("b", "Studio Desktop", "windows", "v1.5.0", now - 3 * 3600, false, "BR") };
	devices_.active = 2;
	device_limit_ = {};
	if (kind == "limit") {
		// a new laptop, the account's 3 devices elsewhere: no license here yet, the dialog
		l.entitlement = Entitlement::None;
		l.notice = Notice::DeviceLimit;
		l.message = "Device limit reached: your plan allows 3 devices. Sign out another device to use the company features on this computer.";
		device_limit_.known = true;
		device_limit_.limit = 3;
		device_limit_.enforced = true;
		device_limit_.devices = { entry("b", "Studio Desktop", "windows", "v1.5.0", now - 3 * 3600, false, "BR"),
			entry("c", "Office MacBook", "macos", "v1.5.0", now - 26 * 3600, false, "BR"),
			entry("d", "ThinkPad (Linux)", "linux", "v1.4.2", now - 9 * 86400, false, "PT") };
		device_limit_.active = 3;
		devices_.devices = device_limit_.devices;
		devices_.devices.insert(devices_.devices.begin(), entry("e", device_name_.empty() ? "New MacBook Air" : device_name_.c_str(), "macos", "v1.5.0", 0, true, ""));
		devices_.devices.front().active = false;
		devices_.active = 3;
		++device_limit_serial_;
	}
	if (kind == "revoked") {
		l.notice = Notice::DeviceRevoked;
		l.message = "This computer was signed out of your account from another device. The company features stay on here until the license runs out; "
					"to keep them, sign out and sign in again on this computer.";
	}
	if (kind == "killed") {
		l.notice = Notice::VersionUnsupported;
		lic.status = "version_unsupported";
		lic.features.clear();
		l.message = "This version of Odin is no longer supported for premium features: update Odin. The editor itself keeps working.";
	}
	if (kind == "blocked") l.message = "This account is blocked: the company features are off. The editor works as usual.";
	if (kind == "grace") l.message = "Odin Cloud could not be reached to renew the license: the company features stay on for a few more days.";
	phase_ = Phase::SignedIn;
	license_ = l;
	last_entitlement_ = l.entitlement;
	license_pending_ = kind == "grace";
	message_.clear();
	changed();
}

} // namespace ed
