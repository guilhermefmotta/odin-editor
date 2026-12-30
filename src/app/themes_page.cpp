#include "app/themes_page.hpp"

#include "app/editor_app.hpp"
#include "app/theme_gallery.hpp"
#include "core/config.hpp"
#include "core/files.hpp"
#include "core/raven.hpp"
#include "core/theme_library.hpp"
#include "core/signals_sources.hpp"
#include "core/toml_edit.hpp"

namespace ed {

ThemesPage::ThemesPage(EditorApp& app, Rid scope) : app_(app), scope_(scope) {
	browse_ = find("set.theme.browse");
	import_ = find("set.theme.import");
	remove_ = find("set.theme.remove");
	info_ = find("set.theme.info");
	light_ = find("set.theme.light");
	dark_ = find("set.theme.dark");
	for (Rid b : { browse_, import_, remove_ })
		if (b != R_INVALID_ID) Rbutton_set_clicked_callback(b, &ThemesPage::on_button, this);
	for (Rid c : { light_, dark_ })
		if (c != R_INVALID_ID) Rcombo_box_set_changed_callback(c, &ThemesPage::on_combo, this);
}

Rid ThemesPage::find(const char* name) const { return scope_ == R_INVALID_ID ? R_INVALID_ID : Rwidget_find(scope_, name); }

void ThemesPage::fill() {
	filling_ = true;
	const Config& c = app_.config();
	auto fill_combo = [](Rid combo, std::vector<std::string>& names, bool dark, const std::string& current) {
		if (combo == R_INVALID_ID) return;
		Rcombo_box_clear_items(combo);
		names.clear();
		int selected = -1;
		for (const themes::Info& i : themes::all()) {
			if (i.dark != dark && i.name != current) continue;
			if (i.name == current) selected = static_cast<int>(names.size());
			names.push_back(i.name);
			Rcombo_box_add_item(combo, i.title.c_str());
		}
		if (selected < 0 && !current.empty()) { // one of Raven's looks
			selected = static_cast<int>(names.size());
			names.push_back(current);
			Rcombo_box_add_item(combo, current.c_str());
		}
		if (selected >= 0) Rcombo_box_set_selected(combo, selected);
	};
	fill_combo(light_, light_names_, false, c.theme_light);
	fill_combo(dark_, dark_names_, true, c.theme_dark);
	filling_ = false;
	show(c.theme.empty() ? "System" : c.theme);
}

void ThemesPage::show(const std::string& name) {
	shown_ = name;
	const themes::Info* t = name == "System" ? nullptr : themes::find(name);
	if (remove_ != R_INVALID_ID) Rwidget_set_enabled(remove_, t && t->user ? R_TRUE : R_FALSE);
	std::string info;
	if (name == "System") {
		info = "Light: " + themes::title_of(app_.config().theme_light) + " \xC2\xB7 Dark: " + themes::title_of(app_.config().theme_dark);
	} else if (t && !t->author.empty()) {
		info = (t->user ? "Installed \xC2\xB7 " : "VS Code theme \xC2\xB7 ") + t->author;
		if (!t->license.empty()) info += " \xC2\xB7 " + t->license;
	} else if (t) {
		info = t->dark ? "Dark \xC2\xB7 Odin" : "Light \xC2\xB7 Odin";
	}
	if (info_ != R_INVALID_ID) set_text(info_, info);
}

void ThemesPage::write(const char* key, const std::string& value) {
	const fs::path path = Config::user_file();
	Config::write_default(app_.config());
	std::string text;
	files::read(path, text);
	files::write(path, toml_edit::set(std::move(text), "", key, toml_edit::quote(value)));
	signals_sources::config_written("", key, value);
}

void ThemesPage::on_button(Rid button, void* user_data) {
	auto* self = static_cast<ThemesPage*>(user_data);
	if (button == self->browse_) {
		if (self->on_leave) self->on_leave();
		post_ui([self] { self->app_.theme_gallery().open({}, true); });
	} else if (button == self->import_) {
		if (self->on_leave) self->on_leave();
		post_ui([self] { self->app_.theme_gallery().import_file({}, true); });
	} else if (button == self->remove_) {
		const themes::Info* t = themes::find(self->shown_);
		if (!t || !t->user) return;
		const std::string name = t->name, title = t->title;
		Config& c = self->app_.config();
		if (!themes::remove(name)) return;
		// a theme in use falls back to the system's
		if (c.theme == name) self->app_.theme_gallery().use("System");
		if (c.theme_light == name) {
			c.theme_light = "CupertinoLight";
			self->write("theme_light", c.theme_light);
		}
		if (c.theme_dark == name) {
			c.theme_dark = "MidnightCupertino";
			self->write("theme_dark", c.theme_dark);
		}
		self->app_.status("Removed the theme {}", title);
		if (self->on_changed) self->on_changed();
	}
}

void ThemesPage::on_combo(Rid combo, int index, void* user_data) {
	auto* self = static_cast<ThemesPage*>(user_data);
	if (self->filling_ || index < 0) return;
	const bool light = combo == self->light_;
	const std::vector<std::string>& names = light ? self->light_names_ : self->dark_names_;
	if (index >= static_cast<int>(names.size())) return;
	Config& c = self->app_.config();
	(light ? c.theme_light : c.theme_dark) = names[static_cast<size_t>(index)];
	self->write(light ? "theme_light" : "theme_dark", names[static_cast<size_t>(index)]);
	if (c.theme == "System" || c.theme.empty()) self->app_.use_theme("System");
	self->show(self->shown_);
}

} // namespace ed
