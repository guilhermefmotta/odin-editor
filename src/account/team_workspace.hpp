// Team Workspace (docs/cloud.md, "Team Workspace"), the premium feature for companies: a team's
// shared teammates (agent Markdown with their look), skills, approval rules and routine templates,
// versioned in Odin Cloud. Admins publish, members pull; the backend checks the license, the plan
// and the role on every call. This is the local side, pure (unit tested): what of this computer
// can be published, and what a pull writes where.
//
//   teammate        <config>/teammates/<name>.md
//   skill           <config>/skills/<name>/ (SKILL.md + its text files)
//   approval_rules  <config>/approval-rules.json (a pull adds the team's rules, never removes yours)
//   routine         <config>/routines.toml (a pulled routine arrives turned off: a template)
//
// What a pull replaced is kept in <config>/team-workspace/backup/ first.
#pragma once

#include "core/json.hpp"

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace ed::account {

namespace fs = std::filesystem;

struct TeamAsset {
	std::string kind; // "teammate", "skill", "approval_rules", "routine"
	std::string name;
	std::string content;
	std::vector<std::pair<std::string, std::string>> files; // a skill's other files: path in its folder, text
	int version = 0;
	bool deleted = false;
	int64_t updated_at = 0; // ms
	std::string updated_by, sha256;
	std::string key() const { return kind + "__" + name; }
};

struct TeamMember {
	std::string uid, email, role;
};

struct TeamInfo {
	bool in_team = false;
	std::string id, name, plan, billing_status, role;
	int seats = 0, seats_used = 0;
	bool entitled = false;
	std::vector<TeamMember> members; // admins only
	std::vector<TeamAsset> assets;   // the index: no content
	bool admin() const { return role == "admin"; }
};

// teamInfo / teamPull results -> structures
TeamInfo parse_team_info(const Json& result);
std::vector<TeamAsset> parse_assets(const Json& list);
Json asset_to_json(const TeamAsset& asset); // for teamPush

bool valid_asset_name(std::string_view name);
// "My Skill!" -> "My-Skill" (what a local name becomes as an asset's name; "" when nothing is left)
std::string asset_name_of(std::string_view local);
std::string_view kind_label(std::string_view kind); // "Teammate", "Skill"...

struct LocalPaths {
	fs::path teammates_dir, skills_dir, approval_rules_file, routines_file, state_dir;
	static LocalPaths in(const fs::path& config_dir);
	fs::path state_file() const { return state_dir / "state.json"; }
};

// What this computer has that can be published (by kind; empty `kinds`: all)
std::vector<TeamAsset> collect_local(const LocalPaths& paths);
// the hash of an asset's content and files (what "changed since the last pull" compares)
std::string local_hash(const TeamAsset& asset);

// What the last pull / push left: per asset key, the version and the local hash then.
struct SyncState {
	std::string team_id;
	int64_t last_pull = 0; // ms, the `since` of the next pull
	std::map<std::string, std::pair<int, std::string>> assets;
	static SyncState load(const fs::path& file);
	bool save(const fs::path& file) const;
};

struct ApplyReport {
	int added = 0, updated = 0, removed = 0, unchanged = 0;
	std::vector<std::string> notes; // "kept a backup of revi.md", "routine 'nightly' arrives turned off"
	std::string summary() const;
};
// Writes the pulled assets into place (backups first) and records them in `state`.
ApplyReport apply_pulled(const LocalPaths& paths, const std::vector<TeamAsset>& assets, SyncState& state, int64_t now_ms);

} // namespace ed::account
