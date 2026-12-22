// Settings › Appearance, under the theme list: Browse VS Code Themes… (app/theme_gallery), Import
// Theme File…, Remove (a theme the user installed), where the selected theme comes from (its
// publisher and license) and the two themes "System" follows (theme_light / theme_dark).
// The list itself (its preview, Apply / Cancel) stays SettingsModal's.
#pragma once

#include <Raven.h>

#include <functional>
#include <string>
#include <vector>

namespace ed {

class EditorApp;

class ThemesPage {
public:
	// `scope`: the settings' widgets (set.theme.*)
	ThemesPage(EditorApp& app, Rid scope);
	ThemesPage(const ThemesPage&) = delete;
	ThemesPage& operator=(const ThemesPage&) = delete;

	void fill();
	// the theme selected in the list ("System" or a name)
	void show(const std::string& name);
	// the list is to be filled again (a theme removed)
	std::function<void()> on_changed;
	// Settings closes for the gallery (one sheet at a time) and opens again after it
	std::function<void()> on_leave;

private:
	Rid find(const char* name) const;
	void write(const char* key, const std::string& value);
	static void on_button(Rid button, void* user_data);
	static void on_combo(Rid combo, int index, void* user_data);

	EditorApp& app_;
	Rid scope_ = R_INVALID_ID;
	Rid browse_ = R_INVALID_ID, import_ = R_INVALID_ID, remove_ = R_INVALID_ID, info_ = R_INVALID_ID, light_ = R_INVALID_ID, dark_ = R_INVALID_ID;
	std::vector<std::string> light_names_, dark_names_;
	std::string shown_;
	bool filling_ = false;
};

} // namespace ed
