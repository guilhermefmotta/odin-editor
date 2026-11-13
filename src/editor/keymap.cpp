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
	c.add("keymap.cycle", "Set Keymap Mode (cycle)", "", [this] {
		set_mode(static_cast<KeymapMode>((static_cast<int>(mode()) + 1) % 3));
	});
	refresh_buttons();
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

void Keymap::refresh_buttons() {
	static const char* const names[] = { "mode.default", "mode.vim", "mode.emacs" };
	for (int i = 0; i < 3; ++i) set_class(app_.widget(names[i]), "active", static_cast<int>(mode()) == i);
}

} // namespace ed
