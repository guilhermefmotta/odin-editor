// Plugins › Browse (docs/plans/plugins.md P5, G2): the marketplace on the public GitHub index.
// - A card per plugin of the index (icon, name, publisher, description, tags), searched with the fzf
//   port; "Recommended for this workspace" (the folders' .odin/plugins.toml) first.
// - The selected plugin: its package downloaded and checked (SHA-256, the publisher's Ed25519
//   signature, the key pinned on first use), its permissions and its README shown, then Install /
//   Update / Uninstall. An install asks for its permissions first; an update only for new ones; a
//   publisher key that changed is a warning the user must accept.
// - Updates: a badge on the sheet and "Update All". The kill switch: installed versions the index
//   revoked are disabled with a notice (checked when the index is fetched, and at startup when
//   plugins are installed).
// Mounted as the Browse tab of the Plugins modal (mount()). Installs, uninstalls and the switch go
// through the plugin manager, which asks for the permissions and applies what a plugin adds.
#pragma once

#include "app/module.hpp"
#include "core/raven.hpp"
#include "plugins/plugin_market.hpp"

#include <Raven.h>

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace ed {

class ModalPanel;
class RichList;
namespace session {
class ChatView;
class Conversation;
} // namespace session

class PluginBrowse : public Module {
public:
	explicit PluginBrowse(EditorApp& app);
	~PluginBrowse() override;
	void init() override;
	void shutdown() override;

	// the sheet of its own, the index fetched when it was not yet
	void open(const std::string& query = {});
	// the Browse tab's content goes into `parent` (instead of a sheet of its own)
	bool mount(Rid parent);
	Rid widget() const { return root_; }
	// set by the plugin manager: shows the Plugins modal on its Browse tab (calling mount())
	std::function<void()> open_host;
	// the kill switch changed a plugin on disk (UI thread): the plugin manager takes it out or applies it again
	std::function<void(const std::string& id)> on_changed;
	// the plugin manager installed, removed, enabled or disabled something: shown
	void installed_changed();
	// updates the index has for the installed plugins (the tab's badge)
	size_t update_count() const { return updates_.size(); }

	// the `[plugins] index` setting (editor.toml), else the default
	std::string index_url() const;

	// tests / screenshots: open[:query], close, search:<q>, select:<id>, install:<id>, approve, cancel,
	// trust, update:<id>, updateall, uninstall:<id>, enable:<id>, disable:<id>, index:<url>, refresh, dump
	void test(const std::string& what);

private:
	struct Details {
		enum class State { None, Loading, Ready, Failed } state = State::None;
		std::string version; // the version the details are of
		plugins::Prepared prepared;
	};
	enum class Pending { None, KeyChange };
	struct UpdateRun { // Update All, one after the other
		std::vector<std::pair<std::string, plugins::Prepared>> ready, ask;
		std::vector<std::string> done, failed;
	};

	bool build(Rid parent);
	void shown();
	void show_status();
	void select_first();
	void refresh(bool user);
	void on_index(plugins::LoadResult result, std::vector<plugins::Revoked> killed, bool user);
	void reload_installed();
	void fill_list();
	void select(const std::string& id);
	void show_selected();
	void prepare_selected(bool accept_key);
	void install_clicked();
	void install(const std::string& id);
	void stage_and_install(const plugins::Prepared& prepared, std::function<void(bool ok, const std::string& error)> done);
	void next_update(const std::shared_ptr<UpdateRun>& run);
	void uninstall(const std::string& id);
	void set_enabled(const std::string& id, bool on);
	void update_all();
	void load_icon(const plugins::IndexPlugin& plugin);
	void set_status(const std::string& text);
	void set_notice(const std::string& text);
	void changed(const std::string& id);
	const plugins::IndexPlugin* selected_plugin() const;
	const plugins::IndexVersion* target_version(const plugins::IndexPlugin& plugin) const;
	std::vector<plugins::fs::path> workspace_roots() const;

	std::unique_ptr<ModalPanel> modal_;
	std::unique_ptr<RichList> list_;
	std::unique_ptr<session::Conversation> readme_conv_;
	std::unique_ptr<session::ChatView> readme_view_;
	uint32_t revision_ = 0;
	Rid root_ = R_INVALID_ID;
	Rid search_ = R_INVALID_ID, status_ = R_INVALID_ID, notice_ = R_INVALID_ID, notice_text_ = R_INVALID_ID;
	Rid title_ = R_INVALID_ID, meta_ = R_INVALID_ID, description_ = R_INVALID_ID, perms_ = R_INVALID_ID, trust_ = R_INVALID_ID;
	Rid icon_ = R_INVALID_ID, iconbox_ = R_INVALID_ID, letters_ = R_INVALID_ID;
	Rid install_ = R_INVALID_ID, uninstall_ = R_INVALID_ID, enable_ = R_INVALID_ID, update_all_ = R_INVALID_ID, refresh_ = R_INVALID_ID;
	Rid keywarn_ = R_INVALID_ID, keywarn_text_ = R_INVALID_ID;

	plugins::MarketPaths paths_;
	std::optional<plugins::Index> index_;
	plugins::LoadResult load_; // the last fetch (offline, error, when)
	bool loading_ = false;
	std::string query_;
	std::vector<std::string> recommended_;
	std::map<std::string, plugins::MarketInstalled> installed_;
	std::vector<plugins::Update> updates_;
	std::map<std::string, Details> details_;
	std::string selected_;
	Pending pending_ = Pending::None;
	bool busy_ = false; // an install / update / uninstall running
	std::string notice_text_value_;
	std::map<std::string, Rid> icons_;
	std::set<std::string> icon_loading_;
	Timer search_timer_;
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace ed
