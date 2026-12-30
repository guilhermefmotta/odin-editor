// The Plugins modal (ui/panels/plugins.xml): the Installed tab (the list, a plugin's details and
// actions, Install from File… / URL…) and the Browse tab, where the marketplace (plugin_browse) puts its
// view. The plugin manager owns it (plugin_manager.hpp).
#pragma once

#include <Raven.h>

#include <memory>
#include <string>
#include <vector>

namespace ed {

class EditorApp;
class ModalPanel;
class PluginManager;
class RichList;

class PluginsModal {
public:
	PluginsModal(EditorApp& app, PluginManager& manager);
	~PluginsModal();

	void open();
	void close();
	bool visible() const;
	// the list and the details again (a plugin installed, enabled, removed)
	void refresh();
	// opened on its Browse tab
	void browse();
	void show_browse(bool browse);

	// EDITOR_RUN "plugins:open", "close", "select:<n>", "browse", "installed", "filter:<t>", "dump"; false: not one of its
	bool test(const std::string& command);

private:
	bool build();
	void fill_list();
	void fill_details();
	std::string selected_id() const;
	void toggle_selected();
	void uninstall_selected();
	void reveal_selected();

	EditorApp& app_;
	PluginManager& manager_;
	std::unique_ptr<ModalPanel> modal_;
	std::unique_ptr<RichList> list_, details_;
	Rid root_ = R_INVALID_ID, filter_ = R_INVALID_ID, count_ = R_INVALID_ID;
	Rid title_ = R_INVALID_ID, meta_ = R_INVALID_ID, description_ = R_INVALID_ID, note_ = R_INVALID_ID;
	Rid toggle_ = R_INVALID_ID, uninstall_ = R_INVALID_ID, reveal_ = R_INVALID_ID, file_ = R_INVALID_ID, url_ = R_INVALID_ID;
	Rid tab_installed_ = R_INVALID_ID, tab_browse_ = R_INVALID_ID, installed_box_ = R_INVALID_ID, browse_ = R_INVALID_ID;
	Rid restart_ = R_INVALID_ID, tabs_space_ = R_INVALID_ID;
	std::vector<std::string> row_ids_; // the list's rows: a plugin id, "" a header, "rec:<id>" a recommendation
	bool browsing_ = false;
	bool filling_ = false;
};

} // namespace ed
