#include "editor/keymap.hpp"

#include "app/editor_app.hpp"
#include "core/raven.hpp"

namespace ed {

Keymap::Keymap(EditorApp& app) : Module(app), vim_(make_vim_layer(app)), emacs_(make_emacs_layer(app)) {}
Keymap::~Keymap() = default;

KeymapMode Keymap::mode() const { return app_.config().keymap; }

void Keymap::init() {
	auto& c = app_.commands();
	c.add("keymap.default", "Keymap: Default", "", [this] { set_mode(KeymapMode::Default); });
	c.add("keymap.vim", "Keymap: Vim", "", [this] { set_mode(KeymapMode::Vim); });
	c.add("keymap.emacs", "Keymap: Emacs", "", [this] { set_mode(KeymapMode::Emacs); });
	// the pane footer's keymap button: a menu of the three modes
	c.add("keymap.menu", "Choose Keymap Mode...", "", [this] {
		if (menu_ != R_INVALID_ID) Rwidget_destroy(menu_);
		menu_ = Rwidget_create(R_WIDGET_MENU);
		static const char* const titles[] = { "Default", "Vim", "Emacs" };
		static const char* const actions[] = { "keymap.default", "keymap.vim", "keymap.emacs" };
		for (int i = 0; i < 3; ++i) {
			const Rid item = Rmenu_add_item(menu_, titles[i]);
			Rmenu_item_set_checkable(item, R_TRUE);
			Rmenu_item_set_checked(item, static_cast<int>(mode()) == i);
			Rwidget_set_action(item, actions[i]);
		}
		float x = 0, y = 0;
		Rwindow_get_mouse_position(app_.window(), &x, &y);
		Rmenu_open(menu_, app_.window(), x, y - 90.0f);
	});
	c.add("keymap.cycle", "Set Keymap Mode (cycle)", "", [this] {
		set_mode(static_cast<KeymapMode>((static_cast<int>(mode()) + 1) % 3));
	});
}

void Keymap::set_mode(KeymapMode mode) {
	app_.config().keymap = mode;
	vim_->reset();
	emacs_->reset();
	refresh_buttons();
	app_.refresh_chrome();
	app_.status("Keymap: {}", mode == KeymapMode::Vim ? "Vim" : mode == KeymapMode::Emacs ? "Emacs" : "default");
}

bool Keymap::editor_event(Document& doc, const REvent& event) {
	switch (mode()) {
	case KeymapMode::Vim: return vim_->handle(doc, event);
	case KeymapMode::Emacs: return emacs_->handle(doc, event);
	default: return false;
	}
}

std::string Keymap::label() const {
	switch (mode()) {
	case KeymapMode::Vim: return vim_->label();
	case KeymapMode::Emacs: return emacs_->label();
	default: return "NORMAL";
	}
}

void Keymap::refresh_buttons() { app_.refresh_chrome(); }

std::string Keymap::footer_label() const {
	switch (mode()) {
	case KeymapMode::Vim: return "VIM · " + std::string(vim_->label());
	case KeymapMode::Emacs: return "EMACS";
	default: return "DEFAULT";
	}
}

} // namespace ed
