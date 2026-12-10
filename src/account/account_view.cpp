#include "account/account_view.hpp"

#include "account/crypto.hpp"
#include "core/avatar_text.hpp"

#include <format>

namespace ed::account {

namespace {

bool usable(Entitlement e) { return e == Entitlement::Active || e == Entitlement::Grace; }

std::string in_time(int64_t seconds) {
	if (seconds < 3600) return "less than an hour";
	if (seconds < 86400) {
		const int64_t h = seconds / 3600;
		return std::format("{} hour{}", h, h == 1 ? "" : "s");
	}
	const int64_t d = seconds / 86400;
	return std::format("{} day{}", d, d == 1 ? "" : "s");
}

} // namespace

std::string_view dot_name(StatusDot dot) {
	switch (dot) {
	case StatusDot::None: return "none";
	case StatusDot::Green: return "green";
	case StatusDot::Amber: return "amber";
	case StatusDot::Red: return "red";
	}
	return "none";
}

StatusDot status_dot(bool signed_in, const LicenseState& state, int64_t now, bool revalidation_pending) {
	if (!signed_in) return StatusDot::None;
	// what Odin Cloud said about this device: off (red) or on until it runs out (amber)
	switch (state.notice) {
	case Notice::DeviceBlocked:
	case Notice::VersionUnsupported: return StatusDot::Red;
	case Notice::DeviceLimit: return usable(state.entitlement) ? StatusDot::Amber : StatusDot::Red;
	case Notice::DeviceRevoked: return usable(state.entitlement) ? StatusDot::Amber : StatusDot::Red;
	case Notice::None: break;
	}
	switch (state.entitlement) {
	case Entitlement::Blocked:
	case Entitlement::Expired:
	case Entitlement::Invalid: return StatusDot::Red;
	case Entitlement::Grace:
	case Entitlement::None: return StatusDot::Amber; // on borrowed time / not obtained yet
	case Entitlement::Active: break;
	}
	if (revalidation_pending) return StatusDot::Amber;
	const int64_t exp = state.verified.license.expires_at;
	if (exp > 0 && exp - now < kExpiringSoonSeconds) return StatusDot::Amber;
	return StatusDot::Green;
}

std::string status_text(bool signed_in, const LicenseState& state, int64_t now, bool revalidation_pending) {
	if (!signed_in) return "Signed out";
	const int64_t exp = state.verified.license.expires_at;
	switch (state.notice) {
	case Notice::DeviceBlocked: return "This computer is blocked";
	case Notice::VersionUnsupported: return "This version is not supported \xE2\x80\x94 update Odin";
	case Notice::DeviceLimit: return "Device limit reached";
	case Notice::DeviceRevoked:
		return usable(state.entitlement) && exp > now ? "Signed out from another device \xC2\xB7 on for " + in_time(exp + kLicenseGraceSeconds - now)
													  : "Signed out from another device";
	case Notice::None: break;
	}
	switch (state.entitlement) {
	case Entitlement::None: return revalidation_pending ? "Not obtained yet (Odin Cloud not reached)" : "Getting your license\xE2\x80\xA6";
	case Entitlement::Blocked: return "Blocked";
	case Entitlement::Expired: return "Expired";
	case Entitlement::Invalid: return "Not valid \xE2\x80\x94 refresh it";
	case Entitlement::Grace: return "Grace period (Odin Cloud not reached)";
	case Entitlement::Active: break;
	}
	if (revalidation_pending) return "Active \xC2\xB7 renewal pending (offline)";
	if (exp > 0 && exp - now < kExpiringSoonSeconds) return "Active \xC2\xB7 expires in " + in_time(exp > now ? exp - now : 0);
	return "Active";
}

Plan plan_of(const LicenseState& state) {
	if (!usable(state.entitlement) || state.notice == Notice::DeviceBlocked) return Plan::Free;
	const std::string& plan = state.verified.license.plan;
	if (plan == "team") return Plan::Team;
	if (plan == "pro") return Plan::Pro;
	return Plan::Free;
}

std::string_view plan_label(Plan plan) {
	switch (plan) {
	case Plan::Free: return "Free";
	case Plan::Pro: return "Pro";
	case Plan::Team: return "Team";
	}
	return "Free";
}

std::string display_name(const Session& s) {
	if (!s.display_name.empty()) return s.display_name;
	if (const size_t at = s.email.find('@'); at != std::string::npos && at > 0) return s.email.substr(0, at);
	if (!s.email.empty()) return s.email;
	return "Signed in";
}

std::string profile_initials(const Session& s) {
	if (!s.display_name.empty()) return avatar::initials(s.display_name);
	if (const size_t at = s.email.find('@'); at != std::string::npos && at > 0) return avatar::initials(s.email.substr(0, at));
	return avatar::initials(s.email);
}

uint32_t profile_color(const Session& s) { return avatar::color(!s.uid.empty() ? s.uid : s.email); }

std::string provider_label(std::string_view provider) {
	if (provider == "google.com") return "Google";
	if (provider == "github.com") return "GitHub";
	if (provider == "emailLink") return "E-mail link";
	if (provider == "password") return "E-mail and password";
	return provider.empty() ? std::string("E-mail") : std::string(provider);
}

std::string avatar_tooltip(bool signed_in, const Session& s, Plan plan) {
	if (!signed_in) return "Account: not signed in (optional) \xC2\xB7 click for the sign-in options";
	std::string tip = display_name(s);
	if (!s.email.empty() && s.email != tip) tip += " \xC2\xB7 " + s.email;
	return tip + " \xC2\xB7 " + std::string(plan_label(plan));
}

std::vector<FeatureRow> feature_rows(bool signed_in, const LicenseState& state) {
	struct Def {
		const char *id, *title, *detail, *plans;
		bool soon;
	};
	static constexpr Def kDefs[] = {
		{ "team_workspace", "Team Workspace", "Your team's teammates, skills, approval rules and routine templates, shared and versioned.", "Team", false },
		{ "shared_policies", "Shared policies", "Approval and tool policies an admin sets once for the whole team.", "Team", true },
		{ "audit_log", "Audit log", "Who ran what, approved what and published what, for compliance.", "Team", true },
		{ "cost_dashboard", "Cost dashboard", "The team's AI usage and spend by person, project and engine.", "Team", true },
		{ "cloud_routines", "Cloud routines", "Routines that keep running in Odin Cloud while your computer sleeps.", "Pro \xC2\xB7 Team", true },
		{ "settings_sync", "Settings sync", "Your settings, keymap and teammates on every computer you sign in to.", "Pro \xC2\xB7 Team", true },
	};
	std::vector<FeatureRow> rows;
	rows.reserve(std::size(kDefs));
	for (const Def& d : kDefs) {
		FeatureRow r;
		r.id = d.id;
		r.title = d.title;
		r.detail = d.detail;
		r.plans = d.plans;
		r.coming_soon = d.soon;
		r.included = signed_in && state.allows(d.id);
		rows.push_back(std::move(r));
	}
	return rows;
}

std::string avatar_cache_name(std::string_view url) { return sha256_hex(url).substr(0, 32) + ".png"; }

bool avatar_cache_fresh(int64_t written_at, int64_t now) { return written_at > 0 && now - written_at >= 0 && now - written_at < kAvatarRefreshSeconds; }

std::string short_id(std::string_view id) {
	if (id.size() <= 8) return std::string(id);
	return std::string(id.substr(0, 8)) + "\xE2\x80\xA6";
}

} // namespace ed::account
