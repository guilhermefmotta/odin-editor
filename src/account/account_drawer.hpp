// The account in the toolbar (docs/cloud.md): the signed-in user's avatar beside the Settings gear
// (the profile picture, else colored initials; signed out, a person glyph) with the license's dot
// (green valid, amber grace / expiring / not renewed, red blocked / expired), and the Account
// drawer it opens ("Account…" in the palette): who, the plan, the license, the team, the premium
// features of each plan; signed out, the sign-in options. Both follow the account's events.
//
// The profile picture is downloaded on the slow queue and kept in <config>/avatar/<hash>.png
// (fetched again at most daily), decoded off the UI thread.
#pragma once

#include "account/team_workspace.hpp"
#include "app/module.hpp"

#include <Raven.h>

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace ed {

class ModalPanel;

class AccountDrawer : public Module {
public:
	explicit AccountDrawer(EditorApp& app);
	~AccountDrawer() override;
	void init() override;
	void shutdown() override;

	void open();
	void toggle();
	bool is_open() const;

private:
	bool build();
	void changed();              // the account's event
	void update_toolbar();
	void fill();
	void fill_team();
	void fill_features();
	void request_team();
	void load_photo(const std::string& url);
	void set_photo(Rid texture);
	// one avatar (the toolbar's, the drawer's): photo / initials / glyph, and its dot
	void show_avatar(Rid glyph, Rid initials, Rid letters, Rid photo, Rid dot, float size);
	Rid w(const char* name) const;
	static void on_button(Rid button, void* user_data);

	// the device-limit dialog (a sheet): the account's devices, each with Sign Out
	void open_device_limit();
	void fill_device_limit();
	struct LimitRow {
		AccountDrawer* self;
		std::string hash;
	};
	std::unique_ptr<ModalPanel> limit_modal_;
	Rid limit_root_ = R_INVALID_ID;
	std::vector<std::unique_ptr<LimitRow>> limit_rows_;
	int limit_serial_ = 0;
	std::string limit_busy_; // the device being signed out

	std::unique_ptr<ModalPanel> modal_;
	Rid root_ = R_INVALID_ID;
	Rid photo_texture_ = R_INVALID_ID;
	std::string photo_url_;   // the picture shown (or being fetched)
	std::string shown_uid_;   // whose team is known
	std::optional<account::TeamInfo> team_;
	std::string team_error_;
	bool team_loading_ = false;
	std::vector<std::pair<Rid, int>> buttons_;
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace ed
