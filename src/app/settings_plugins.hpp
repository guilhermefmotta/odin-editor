// Settings › Plugins (ui/panels/settings_plugins.xml): a group per installed plugin whose manifest
// declares [settings] (core/config_plugins.hpp: the schemas the plugin manager registers), each setting
// a row with its control — a text field, a number, a switch, a menu of options — and its description;
// plus the plugin index ([plugins] index). A change applies at once: Config::set_plugin_setting writes
// [plugins.<id>] in the user's editor.toml (config_changed on the bus tells the plugin).
#pragma once

#include "core/config_plugins.hpp"

#include <Raven.h>

#include <deque>
#include <memory>
#include <string>

namespace ed {

class EditorApp;

class SettingsPluginsPage {
public:
	// the page is made from its XML and added as the last page of `pages` (Settings' switcher)
	SettingsPluginsPage(EditorApp& app, Rid pages);
	~SettingsPluginsPage();
	SettingsPluginsPage(const SettingsPluginsPage&) = delete;
	SettingsPluginsPage& operator=(const SettingsPluginsPage&) = delete;

	bool valid() const { return root_ != R_INVALID_ID; }
	void fill();

private:
	struct Binding {
		SettingsPluginsPage* self;
		std::string plugin;
		plugin_settings::Field field;
	};
	void changed(const Binding& b, const Json& value);
	static void on_check(Rid checkbox, int checked, void* user_data);
	static void on_text(Rid input, const char* text, void* user_data);
	static void on_spin(Rid spin, double value, void* user_data);
	static void on_combo(Rid combo, int index, void* user_data);
	static void on_index(Rid input, const char* text, void* user_data);
	static void on_index_default(Rid button, void* user_data);

	EditorApp& app_;
	Rid root_ = R_INVALID_ID, list_ = R_INVALID_ID, empty_ = R_INVALID_ID, index_ = R_INVALID_ID;
	std::deque<Binding> bindings_;
	bool filling_ = false;
	int listener_ = 0;
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace ed
