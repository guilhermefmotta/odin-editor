#include "account/account_drawer.hpp"

#include "account/account.hpp"
#include "account/account_view.hpp"
#include "account/http.hpp"
#include "app/editor_app.hpp"
#include "app/layout.hpp"
#include "app/settings_modal.hpp"
#include "core/avatar.hpp"
#include "core/files.hpp"
#include "core/modal_panel.hpp"
#include "core/png_encode.hpp"
#include "core/raven.hpp"
#include "hub/hub.hpp"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <format>

namespace ed {

using namespace account;

namespace {

enum Do : int { kGoogle, kGithub, kEmail, kCancel, kRefresh, kTeam, kUpgrade, kSettings, kSignOut };

int64_t now_seconds() {
	return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string escape(std::string_view text) {
	std::string out;
	for (char c : text) {
		if (c == '<') out += "&lt;";
		else if (c == '>') out += "&gt;";
		else if (c == '&') out += "&amp;";
		else if (c == '"') out += "&quot;";
		else out += c;
	}
	return out;
}

std::string date_time(int64_t t) {
	if (t <= 0) return "\xE2\x80\x94";
	const std::time_t tt = static_cast<std::time_t>(t);
	std::tm tm{};
#ifdef _WIN32
	localtime_s(&tm, &tt);
#else
	localtime_r(&tt, &tm);
#endif
	char buf[40];
	std::strftime(buf, sizeof buf, "%d %b %Y, %H:%M", &tm);
	return buf;
}

std::string ago(int64_t t, int64_t now) {
	if (t <= 0) return "never";
	const int64_t d = now - t;
	if (d < 90) return "just now";
	if (d < 3600) return std::format("{} min ago", d / 60);
	if (d < 86400) return std::format("{} h ago", d / 3600);
	return std::format("{} days ago", d / 86400);
}

// the dot's color (macOS system colors, the dark variants on a dark theme)
void dot_color(StatusDot dot, float& r, float& g, float& b) {
	const bool dark = Rtheme_is_dark() != 0;
	uint32_t c = 0x8E8E93;
	if (dot == StatusDot::Green) c = dark ? 0x30D158 : 0x34C759;
	else if (dot == StatusDot::Amber) c = 0xFF9F0A;
	else if (dot == StatusDot::Red) c = dark ? 0xFF453A : 0xFF3B30;
	avatar::rgb(c, r, g, b);
}

void paint_dot(Rid dot, StatusDot state, float ring) {
	if (dot == R_INVALID_ID) return;
	set_visible(dot, state != StatusDot::None);
	if (state == StatusDot::None) return;
	float r, g, b;
	dot_color(state, r, g, b);
	Rborder_set_background(dot, r, g, b, 1.0f);
	if (ring > 0.0f) {
		float wr, wg, wb, wa;
		Rtheme_get_color(R_COLOR_WINDOW, &wr, &wg, &wb, &wa);
		Rborder_set_outline(dot, ring, wr, wg, wb, 1.0f);
	}
}

// the picture, at most 128 px on its longer side (a box filter), as a PNG for the cache
std::string thumbnail_png(const uint8_t* rgba, int w, int h) {
	constexpr int kMax = 128;
	if (w <= kMax && h <= kMax) return encode_png(rgba, w, h);
	const float scale = static_cast<float>(std::max(w, h)) / kMax;
	const int tw = std::max(1, static_cast<int>(w / scale)), th = std::max(1, static_cast<int>(h / scale));
	std::vector<uint8_t> out(static_cast<size_t>(tw) * th * 4);
	for (int y = 0; y < th; ++y) {
		const int y0 = static_cast<int>(y * scale), y1 = std::max(y0 + 1, std::min(h, static_cast<int>((y + 1) * scale)));
		for (int x = 0; x < tw; ++x) {
			const int x0 = static_cast<int>(x * scale), x1 = std::max(x0 + 1, std::min(w, static_cast<int>((x + 1) * scale)));
			uint32_t sum[4] = { 0, 0, 0, 0 };
			for (int sy = y0; sy < y1; ++sy)
				for (int sx = x0; sx < x1; ++sx)
					for (int c = 0; c < 4; ++c) sum[c] += rgba[(static_cast<size_t>(sy) * w + sx) * 4 + c];
			const uint32_t n = static_cast<uint32_t>((y1 - y0) * (x1 - x0));
			for (int c = 0; c < 4; ++c) out[(static_cast<size_t>(y) * tw + x) * 4 + c] = static_cast<uint8_t>(sum[c] / n);
		}
	}
	return encode_png(out.data(), tw, th);
}

} // namespace

AccountDrawer::AccountDrawer(EditorApp& app) : Module(app) {}

AccountDrawer::~AccountDrawer() { *alive_ = false; }

void AccountDrawer::init() {
	app_.commands().add("account.drawer", "Account\xE2\x80\xA6", "", [this] { toggle(); });
	app_.account().on_changed([this, alive = std::weak_ptr<bool>(alive_)] {
		if (const auto a = alive.lock(); a && *a) changed();
	});
	update_toolbar();
}

void AccountDrawer::shutdown() {
	*alive_ = false;
	// while Raven still runs
	if (photo_texture_ != R_INVALID_ID) Rtexture_destroy(photo_texture_);
	photo_texture_ = R_INVALID_ID;
}

Rid AccountDrawer::w(const char* name) const { return root_ != R_INVALID_ID ? find_widget(root_, name) : R_INVALID_ID; }

bool AccountDrawer::build() {
	if (modal_) return root_ != R_INVALID_ID;
	const Rid find = app_.widget("findwidget");
	const Rid overlay = find != R_INVALID_ID ? Rwidget_get_parent(find) : R_INVALID_ID;
	if (overlay == R_INVALID_ID) return false;
	modal_ = std::make_unique<ModalPanel>(overlay, files::generic(app_.ui_dir()), "Account", "person", "acct.content");
	modal_->set_drawer(true);
	modal_->set_size_policy("drawer.account", 0.30f, 1.0f);
	root_ = Rwidget_create_from_xml_file(files::generic(app_.ui_dir() / "panels" / "account.xml").c_str());
	if (root_ == R_INVALID_ID) return false;
	Rwidget_add_child(modal_->content(), root_);
	Rslot_set_fill(root_, 1.0f);
	const std::pair<const char*, int> names[] = { { "acct.d.google", kGoogle }, { "acct.d.github", kGithub }, { "acct.d.email.signin", kEmail },
		{ "acct.d.cancel", kCancel }, { "acct.d.refresh", kRefresh }, { "acct.d.team.open", kTeam }, { "acct.d.upgrade", kUpgrade },
		{ "acct.d.settings", kSettings }, { "acct.d.signout", kSignOut } };
	for (const auto& [name, action] : names) {
		const Rid b = w(name);
		if (b == R_INVALID_ID) continue;
		buttons_.emplace_back(b, action);
		Rbutton_set_clicked_callback(b, &AccountDrawer::on_button, this);
	}
	if (const Rid img = w("acct.d.photo"); img != R_INVALID_ID) {
		Rimage_set_stretch(img, R_STRETCH_COVER);
		Rimage_set_corner_radius(img, 36.0f);
	}
	return true;
}

bool AccountDrawer::is_open() const { return modal_ && modal_->visible(); }

void AccountDrawer::open() {
	if (!build()) return;
	fill();
	modal_->open();
	request_team(); // the team as it is now (one call per opening, no polling)
	app_.account().load_devices(); // and the devices ("2 of 3 devices")
}

void AccountDrawer::toggle() {
	if (is_open()) modal_->close();
	else open();
}

void AccountDrawer::on_button(Rid button, void* user_data) {
	auto* self = static_cast<AccountDrawer*>(user_data);
	int action = -1;
	for (const auto& [b, what] : self->buttons_)
		if (b == button) action = what;
	EditorApp& app = self->app_;
	Account& a = app.account();
	switch (action) {
	case kGoogle: a.sign_in_google(); break;
	case kGithub: a.sign_in_github(); break;
	case kCancel: a.cancel(); break;
	case kRefresh: a.refresh_license(); break;
	case kEmail:
	case kSettings:
		self->modal_->close();
		app.layout().open_settings(SettingsModal::kAccountSection);
		break;
	case kTeam:
		self->modal_->close();
		app.hub().open(Hub::Tab::Team);
		break;
	case kUpgrade: {
		const std::string url = a.cloud().upgrade_url.empty() ? std::string(kUpgradeUrlPlaceholder) : a.cloud().upgrade_url;
		Ropen_url(url.c_str());
		break;
	}
	case kSignOut: a.sign_out(); break;
	default: break;
	}
}

void AccountDrawer::changed() {
	const Account& a = app_.account();
	const account::Session s = a.session();
	// another account (or none): its team is not known yet
	if (s.uid != shown_uid_) {
		shown_uid_ = s.uid;
		team_.reset();
		team_error_.clear();
		if (is_open() && a.signed_in()) request_team();
	}
	load_photo(a.signed_in() ? s.photo_url : std::string());
	update_toolbar();
	if (is_open()) fill();
	// the device limit: the dialog once per time it is reached; closed once it is lifted
	if (a.device_limit_serial() != limit_serial_) {
		limit_serial_ = a.device_limit_serial();
		if (!a.device_limit().devices.empty()) open_device_limit();
	}
	if (limit_modal_ && limit_modal_->visible()) {
		if (a.device_limit().devices.empty() || !a.signed_in()) {
			limit_busy_.clear();
			limit_modal_->close();
		} else {
			if (a.message_is_error()) limit_busy_.clear(); // the sign-out failed: the buttons again
			fill_device_limit();
		}
	}
}

void AccountDrawer::open_device_limit() {
	if (!limit_modal_) {
		const Rid find = app_.widget("findwidget");
		const Rid overlay = find != R_INVALID_ID ? Rwidget_get_parent(find) : R_INVALID_ID;
		if (overlay == R_INVALID_ID) return;
		limit_modal_ = std::make_unique<ModalPanel>(overlay, files::generic(app_.ui_dir()), "Device limit reached", "lock", "acct.limit.content");
		limit_modal_->set_size_policy("sheet.device_limit", 0.42f, 0.44f);
		static const char kXml[] = R"xml(<Border Padding="18,14,18,14"><VBox Spacing="12">
			<Label Name="limit.title" FontSize="17">Sign out another device</Label>
			<Label Name="limit.text" Class="muted" Wrap="true"/>
			<VBox Name="limit.list" Spacing="6"/>
			<Label Name="limit.status" Class="dim" FontSize="11" Wrap="true"/>
			<Spacer Slot.Fill="1"/>
			<HBox Spacing="8">
				<Label Class="dim" FontSize="11" Wrap="true" Slot.Fill="1" Slot.VAlign="Center">The editor works on every computer, signed in or not: only the company features count devices.</Label>
				<Button Name="limit.later" Style="Flat">Not Now</Button>
			</HBox>
		</VBox></Border>)xml";
		limit_root_ = Rwidget_create_from_xml(kXml, sizeof(kXml) - 1);
		if (limit_root_ == R_INVALID_ID) return;
		Rwidget_add_child(limit_modal_->content(), limit_root_);
		Rslot_set_fill(limit_root_, 1.0f);
		Rbutton_set_clicked_callback(find_widget(limit_root_, "limit.later"), [](Rid, void* u) {
			auto* self = static_cast<AccountDrawer*>(u);
			post_ui([self] {
				self->limit_modal_->close();
				self->app_.account().dismiss_device_limit();
			});
		}, this);
	}
	limit_busy_.clear();
	fill_device_limit();
	limit_modal_->open();
}

void AccountDrawer::fill_device_limit() {
	if (limit_root_ == R_INVALID_ID) return;
	const Account& a = app_.account();
	const DeviceList& list = a.device_limit();
	const int limit = list.limit > 0 ? list.limit : 3;
	set_text(find_widget(limit_root_, "limit.text"),
		std::format("Your plan includes the company features on {} computers, and your account already uses them on {}. Sign out one of them to use them on "
					"this computer ({}). A computer signed out gets them back when you sign in on it again.",
			limit, list.devices.size(), a.device_name().empty() ? std::string("this one") : a.device_name()));
	set_text(find_widget(limit_root_, "limit.status"), limit_busy_.empty() ? (a.message_is_error() ? a.message() : std::string()) : "Signing out " + limit_busy_ + "\xE2\x80\xA6");
	const Rid box = find_widget(limit_root_, "limit.list");
	if (box == R_INVALID_ID) return;
	Rwidget_clear_children(box);
	limit_rows_.clear();
	const int64_t now = now_seconds();
	for (const DeviceEntry& d : list.devices) {
		const std::string xml = std::format(
			R"xml(<Border Class="card" Padding="12,8,8,8"><HBox Spacing="10">
				<Image Name="os" Width="18" Height="18" Slot.VAlign="Center"/>
				<VBox Spacing="1" Slot.Fill="1">
					<Label Class="name" FontSize="13">{}</Label>
					<Label Class="dim" FontSize="11">{}</Label>
				</VBox>
				<Button Name="out" Slot.VAlign="Center">Sign Out</Button>
			</HBox></Border>)xml",
			escape(d.name), escape(device_detail(d, now)));
		const Rid row = Rwidget_create_from_xml(xml.c_str(), xml.size());
		if (row == R_INVALID_ID) continue;
		Rwidget_add_child(box, row);
		if (const Rid icon = find_widget(row, "os"); icon != R_INVALID_ID) {
			Rimage_set_texture(icon, app_.icons().get(d.os == "macos" ? "laptop" : "monitor"));
			Rimage_set_tint_text(icon, R_TRUE);
		}
		const Rid out = find_widget(row, "out");
		Rwidget_set_enabled(out, limit_busy_.empty());
		limit_rows_.push_back(std::make_unique<LimitRow>(LimitRow{ this, d.hash }));
		Rbutton_set_clicked_callback(out, [](Rid, void* u) {
			auto* r = static_cast<LimitRow*>(u);
			AccountDrawer* self = r->self;
			const std::string hash = r->hash;
			post_ui([self, hash] {
				for (const DeviceEntry& d : self->app_.account().device_limit().devices)
					if (d.hash == hash) self->limit_busy_ = d.name;
				self->fill_device_limit();
				self->app_.account().revoke_device(hash);
			});
		}, limit_rows_.back().get());
	}
}

void AccountDrawer::request_team() {
	const Account& a = app_.account();
	if (!a.signed_in() || team_loading_) return;
	const License& lic = a.license().verified.license;
	if (plan_of(a.license()) != Plan::Team && lic.team_id.empty()) return;
	team_loading_ = true;
	app_.account().team_info([this, alive = std::weak_ptr<bool>(alive_), uid = shown_uid_](CallResult r, TeamInfo info) {
		const auto a = alive.lock();
		if (!a || !*a) return;
		team_loading_ = false;
		if (uid != shown_uid_) return;
		if (r.ok) {
			team_ = std::move(info);
			team_error_.clear();
		} else team_error_ = r.message.empty() ? "The team could not be read (" + r.status + ")." : r.message;
		if (is_open()) fill();
	});
}

void AccountDrawer::load_photo(const std::string& url) {
	if (url == photo_url_) return;
	photo_url_ = url;
	if (url.empty() || !(url.starts_with("https://") || url.starts_with("http://"))) {
		set_photo(R_INVALID_ID);
		return;
	}
	const fs::path file = files::config_dir() / "avatar" / avatar_cache_name(url);
	run_async_slow([this, url, file, alive = std::weak_ptr<bool>(alive_)] {
		std::error_code ec;
		std::string bytes;
		// the cached picture, fetched again at most daily
		const auto written = fs::last_write_time(file, ec);
		const bool cached = !ec;
		const int64_t age = cached ? std::chrono::duration_cast<std::chrono::seconds>(fs::file_time_type::clock::now() - written).count() : -1;
		if (cached && avatar_cache_fresh(now_seconds() - age, now_seconds())) files::read(file, bytes);
		if (bytes.empty()) {
			HttpRequest request;
			request.url = url;
			request.follow_redirects = true;
			request.max_bytes = 5 * 1024 * 1024;
			request.timeout_seconds = 20;
			const HttpResponse reply = curl_http(request);
			if (reply.ok() && !reply.body.empty()) {
				int w = 0, h = 0;
				if (uint8_t* rgba = Rimage_decode(reply.body.data(), reply.body.size(), &w, &h)) {
					bytes = thumbnail_png(rgba, w, h);
					Rpixels_free(rgba);
					if (!bytes.empty()) {
						fs::create_directories(file.parent_path(), ec);
						files::write(file, bytes);
					}
				}
			}
			// offline: yesterday's picture is better than none
			if (bytes.empty() && cached) files::read(file, bytes);
		}
		int w = 0, h = 0;
		std::vector<uint8_t> pixels;
		if (uint8_t* rgba = bytes.empty() ? nullptr : Rimage_decode(bytes.data(), bytes.size(), &w, &h)) {
			pixels.assign(rgba, rgba + static_cast<size_t>(w) * static_cast<size_t>(h) * 4u);
			Rpixels_free(rgba);
		}
		post_ui([this, alive, url, pixels = std::move(pixels), w, h] {
			const auto a = alive.lock();
			if (!a || !*a || url != photo_url_ || pixels.empty()) return;
			const Rid texture = Rtexture_create_from_pixels(pixels.data(), w, h);
			if (texture == R_INVALID_ID) return;
			Rtexture_set_filter(texture, R_FILTER_LINEAR);
			set_photo(texture);
		});
	});
}

void AccountDrawer::set_photo(Rid texture) {
	const Rid old = photo_texture_;
	photo_texture_ = texture;
	for (const Rid img : { app_.widget("header.account.photo"), w("acct.d.photo") })
		if (img != R_INVALID_ID) Rimage_set_texture(img, texture);
	if (old != R_INVALID_ID) Rtexture_destroy(old);
	update_toolbar();
	if (is_open()) fill();
}

void AccountDrawer::show_avatar(Rid glyph, Rid initials, Rid letters, Rid photo, Rid dot, float size) {
	const Account& a = app_.account();
	const bool in = a.signed_in();
	const account::Session s = a.session();
	const bool has_photo = in && photo_texture_ != R_INVALID_ID;
	set_visible(glyph, !in);
	if (const Rid box = glyph != R_INVALID_ID ? Rwidget_get_parent(glyph) : R_INVALID_ID; box != R_INVALID_ID && box == w("acct.d.glyphbox"))
		set_visible(box, !in);
	set_visible(initials, in && !has_photo);
	set_visible(photo, has_photo);
	if (in && !has_photo && initials != R_INVALID_ID) {
		float r, g, b;
		avatar::rgb(profile_color(s), r, g, b);
		Rborder_set_background(initials, r, g, b, 1.0f);
		const float radius = size * 0.5f;
		Rborder_set_corner_radius(initials, radius, radius, radius, radius);
		set_text(letters, profile_initials(s));
	}
	if (has_photo && photo != R_INVALID_ID) {
		Rimage_set_texture(photo, photo_texture_);
		Rimage_set_stretch(photo, R_STRETCH_COVER);
		Rimage_set_corner_radius(photo, size * 0.5f);
	}
	paint_dot(dot, status_dot(in, a.license(), now_seconds(), a.license_pending()), size > 40.0f ? 2.5f : 1.5f);
}

void AccountDrawer::update_toolbar() {
	const Rid button = app_.widget("header.account");
	if (button == R_INVALID_ID) return;
	const Account& a = app_.account();
	show_avatar(app_.widget("header.account.glyph"), app_.widget("header.account.initials"), app_.widget("header.account.letters"),
		app_.widget("header.account.photo"), app_.widget("header.account.dot"), 24.0f);
	Rwidget_set_tooltip(button, avatar_tooltip(a.signed_in(), a.session(), plan_of(a.license())).c_str());
}

void AccountDrawer::fill() {
	if (root_ == R_INVALID_ID) return;
	const Account& a = app_.account();
	const bool in = a.signed_in();
	const account::Session s = a.session();
	const LicenseState& l = a.license();
	const License& lic = l.verified.license;
	const int64_t now = now_seconds();
	const Plan plan = plan_of(l);
	show_avatar(w("acct.d.glyph"), w("acct.d.initials"), w("acct.d.letters"), w("acct.d.photo"), w("acct.d.dot"), 72.0f);

	// who
	set_text(w("acct.d.name"), in ? display_name(s) : std::string("Not signed in"));
	set_text(w("acct.d.email"), in ? s.email : std::string("Odin works fully without an account"));
	set_visible(w("acct.d.email"), true);
	set_visible(w("acct.d.badges"), in);
	set_text(w("acct.d.plan"), plan_label(plan));
	const Rid chip = w("acct.d.plan.chip"), plan_label_w = w("acct.d.plan");
	set_class(chip, "chip", plan == Plan::Free);
	set_class(chip, "chip-cyan", plan == Plan::Pro);
	set_class(chip, "chip-violet", plan == Plan::Team);
	set_class(plan_label_w, "muted", plan == Plan::Free);
	set_class(plan_label_w, "t-cyan", plan == Plan::Pro);
	set_class(plan_label_w, "t-violet", plan == Plan::Team);
	set_text(w("acct.d.provider"), "via " + provider_label(s.provider));

	// signed out: the sign-in options (the same flow as Settings › Account)
	const Account::Phase phase = a.phase();
	const CloudConfig& cloud = a.cloud();
	set_visible(w("acct.d.out"), !in);
	set_visible(w("acct.d.in"), in);
	const bool busy = phase == Account::Phase::Waiting || phase == Account::Phase::Working;
	set_visible(w("acct.d.wait"), busy && !in);
	set_visible(w("acct.d.code.box"), !a.device_code().empty());
	set_text(w("acct.d.code"), a.device_code());
	Rwidget_set_enabled(w("acct.d.google"), phase == Account::Phase::SignedOut && cloud.google());
	Rwidget_set_enabled(w("acct.d.github"), phase == Account::Phase::SignedOut && cloud.github());
	std::string message = a.message();
	if (message.empty() && !cloud.configured()) message = "Odin Cloud is not set up in this build: signing in is off. The editor is not affected.";
	const Rid msg = w("acct.d.message");
	set_text(msg, message);
	set_visible(msg, !message.empty());
	set_class(msg, "t-red", a.message_is_error());
	set_class(msg, "muted", !a.message_is_error());

	// the license
	if (in) {
		const StatusDot dot = status_dot(in, l, now, a.license_pending());
		paint_dot(w("acct.d.lic.dot"), dot, 0.0f);
		set_text(w("acct.d.lic.status"), status_text(in, l, now, a.license_pending()));
		set_text(w("acct.d.lic.until"), lic.expires_at > 0 ? date_time(lic.expires_at) : std::string("\xE2\x80\x94"));
		set_text(w("acct.d.lic.checked"), l.fetched_at > 0 ? ago(l.fetched_at, now) + " \xC2\xB7 " + date_time(l.fetched_at) : std::string("never"));
		set_text(w("acct.d.lic.install"), short_id(a.install_id()));
		const DeviceList& devices = a.devices();
		set_text(w("acct.d.lic.devices"), devices.known ? device_count_text(devices) : (a.devices_loading() ? std::string("\xE2\x80\xA6") : std::string("\xE2\x80\x94")));
		const Rid refresh = w("acct.d.refresh");
		if (refresh != R_INVALID_ID) {
			Rbutton_set_text(refresh, a.refreshing() ? "Refreshing\xE2\x80\xA6" : "Refresh License");
			Rwidget_set_enabled(refresh, !a.refreshing());
		}
		set_visible(w("acct.d.banner"), !l.message.empty());
		set_text(w("acct.d.banner.text"), l.message);
		const bool red = l.entitlement == Entitlement::Blocked || l.entitlement == Entitlement::Expired || l.entitlement == Entitlement::Invalid ||
			l.notice == Notice::VersionUnsupported || l.notice == Notice::DeviceLimit;
		set_class(w("acct.d.banner"), "chip-red", red);
		set_class(w("acct.d.banner"), "chip-amber", !red);
		fill_team();
		fill_features();
	}
	set_visible(w("acct.d.signout"), in);
}

void AccountDrawer::fill_team() {
	const Account& a = app_.account();
	const License& lic = a.license().verified.license;
	const bool show = plan_of(a.license()) == Plan::Team || !lic.team_id.empty() || (team_ && team_->in_team);
	set_visible(w("acct.d.team.title"), show);
	set_visible(w("acct.d.team"), show);
	if (!show) return;
	const bool known = team_ && team_->in_team;
	const std::string role = known ? team_->role : lic.role;
	set_text(w("acct.d.team.name"), known && !team_->name.empty() ? team_->name : (lic.team_id.empty() ? std::string("\xE2\x80\x94") : lic.team_id));
	set_text(w("acct.d.team.role"), role == "admin" ? "Admin" : role == "member" ? "Member" : role.empty() ? std::string("\xE2\x80\x94") : role);
	set_text(w("acct.d.team.seats"), known && team_->seats > 0 ? std::format("{} of {} used", team_->seats_used, team_->seats)
											 : (team_loading_ ? std::string("\xE2\x80\xA6") : std::string("\xE2\x80\x94")));
	const Rid members = w("acct.d.team.members");
	const bool has_members = known && !team_->members.empty();
	set_visible(w("acct.d.team.members.row"), has_members);
	if (members != R_INVALID_ID) {
		Rwidget_clear_children(members);
		if (has_members) {
			constexpr size_t kPreview = 5;
			for (size_t i = 0; i < team_->members.size() && i < kPreview; ++i) {
				const TeamMember& m = team_->members[i];
				const std::string xml = avatar::xml(m.email.substr(0, m.email.find('@')), 22.0f, m.email + (m.role == "admin" ? " \xC2\xB7 admin" : ""));
				if (const Rid face = Rwidget_create_from_xml(xml.c_str(), xml.size()); face != R_INVALID_ID) Rwidget_add_child(members, face);
			}
			if (team_->members.size() > kPreview) {
				const std::string more = std::format(R"(<Label Class="dim" Slot.VAlign="Center">+{}</Label>)", team_->members.size() - kPreview);
				if (const Rid label = Rwidget_create_from_xml(more.c_str(), more.size()); label != R_INVALID_ID) Rwidget_add_child(members, label);
			}
		}
	}
	const Rid note = w("acct.d.team.note");
	std::string text = team_error_;
	if (text.empty() && known && !has_members && team_->role != "admin") text = "The member list is shown to the team's admins.";
	set_text(note, text);
	set_visible(note, !text.empty());
	Rwidget_set_enabled(w("acct.d.team.open"), a.entitled("team_workspace"));
}

void AccountDrawer::fill_features() {
	const Rid box = w("acct.d.features");
	if (box == R_INVALID_ID) return;
	Rwidget_clear_children(box);
	const Account& a = app_.account();
	const std::vector<FeatureRow> rows = feature_rows(a.signed_in(), a.license());
	for (size_t i = 0; i < rows.size(); ++i) {
		const FeatureRow& f = rows[i];
		const std::string soon = f.coming_soon ? R"(<Border Class="chip" Padding="6,0" Slot.VAlign="Center"><Label Class="dim" FontSize="10">Coming soon</Label></Border>)" : "";
		const std::string xml = std::format(
			R"xml(<VBox Spacing="0">{}
				<HBox Spacing="10" Slot.Padding="8,7,8,7">
					<Image Name="i" Width="15" Height="15" Slot.VAlign="Top" Slot.Padding="0,2,0,0"/>
					<VBox Spacing="2" Slot.Fill="1">
						<HBox Spacing="6"><Label FontSize="13" Slot.VAlign="Center">{}</Label>{}</HBox>
						<Label Class="dim" Wrap="true">{}</Label>
					</VBox>
					<Label Class="{}" FontSize="11" Slot.VAlign="Top" Slot.Padding="0,2,0,0">{}</Label>
				</HBox></VBox>)xml",
			i == 0 ? "" : R"(<Separator Slot.Padding="33,0,8,0"/>)", escape(f.title), soon, escape(f.detail), f.included ? "t-emerald" : "dim", escape(f.plans));
		const Rid row = Rwidget_create_from_xml(xml.c_str(), xml.size());
		if (row == R_INVALID_ID) continue;
		Rwidget_add_child(box, row);
		if (const Rid icon = find_widget(row, "i"); icon != R_INVALID_ID) {
			Rimage_set_texture(icon, app_.icons().get(f.included ? "check" : "lock"));
			if (f.included) {
				float r, g, b;
				avatar::rgb(Rtheme_is_dark() ? 0x30D158 : 0x248A3D, r, g, b);
				Rimage_set_tint_color(icon, r, g, b, 1.0f);
			} else Rimage_set_tint_text(icon, R_TRUE);
		}
	}
	if (const Rid up = w("acct.d.upgrade"); up != R_INVALID_ID) Rbutton_set_text(up, plan_of(a.license()) == Plan::Team ? "Contact Sales \xE2\x86\x97" : "Upgrade / Contact Sales \xE2\x86\x97");
}

} // namespace ed
