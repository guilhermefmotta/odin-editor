// What the account looks like in the window (the toolbar's avatar, the Account drawer), pure:
// the initials and color of the avatar, the status dot of the license, the plan, the provider's
// name, the premium features with what each plan includes, the avatar's cache file. No window,
// no network: unit tested (tests/unit_account.cpp).
#pragma once

#include "account/firebase_api.hpp"
#include "account/license.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace ed::account {

// the avatar's small dot: the license at a glance
enum class StatusDot : uint8_t {
	None,  // signed out: no dot
	Green, // a valid license
	Amber, // grace period, expiring within 3 days, or a license not yet / not newly obtained (offline)
	Red,   // blocked, expired, or a license that does not verify
};
std::string_view dot_name(StatusDot dot);
constexpr int64_t kExpiringSoonSeconds = 3 * 86400;
// `revalidation_pending`: the last attempt to renew the license did not reach Odin Cloud
StatusDot status_dot(bool signed_in, const LicenseState& state, int64_t now, bool revalidation_pending);
// the words for the dot ("Active", "Expires in 2 days", "Grace period"...)
std::string status_text(bool signed_in, const LicenseState& state, int64_t now, bool revalidation_pending);

enum class Plan : uint8_t { Free, Pro, Team };
// the plan the license gives now (Free without a usable one)
Plan plan_of(const LicenseState& state);
std::string_view plan_label(Plan plan);

// the name shown: the profile's name, else the e-mail's local part, else "Signed in"
std::string display_name(const Session& session);
std::string profile_initials(const Session& session);
// 0xRRGGBB, the same account always the same color (from the uid)
uint32_t profile_color(const Session& session);
// "google.com" -> "Google", "github.com" -> "GitHub", "emailLink" -> "E-mail link", "password" -> "E-mail and password"
std::string provider_label(std::string_view provider);
// the toolbar's tooltip: "name · email · plan" (signed out: what clicking does)
std::string avatar_tooltip(bool signed_in, const Session& session, Plan plan);

// The premium features and the plans that include them (the drawer's list).
struct FeatureRow {
	std::string id;      // the license's feature name ("team_workspace")
	std::string title, detail;
	std::string plans;   // "Team", "Pro · Team", "Free · Pro · Team"
	bool coming_soon = false;
	bool included = false; // unlocked for this account now
};
std::vector<FeatureRow> feature_rows(bool signed_in, const LicenseState& state);

// the profile picture's cache file name: <hash of the address>.png
std::string avatar_cache_name(std::string_view url);
// a cached picture younger than a day is used as is (refreshed at most daily)
constexpr int64_t kAvatarRefreshSeconds = 86400;
bool avatar_cache_fresh(int64_t written_at, int64_t now);
// "a1b2c3d4…" (the install id's first 8 characters)
std::string short_id(std::string_view id);

} // namespace ed::account
