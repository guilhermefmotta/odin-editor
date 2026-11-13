// Keymaps: the default keys are window shortcuts (CommandRegistry); a
// KeymapLayer (Vim, Emacs) sees the key events of the editors first.
#pragma once

#include "app/module.hpp"
#include "core/config.hpp"

#include <Raven.h>

#include <memory>
#include <string>

namespace ed {

class Document;

class KeymapLayer {
public:
	virtual ~KeymapLayer() = default;
	// forgets every pending state (counts, operators, prefixes)
	virtual void reset() = 0;
	// R_EVENT_KEY_DOWN and R_EVENT_TEXT of an editor; true consumes the event
	virtual bool handle(Document& doc, const REvent& event) = 0;
	// the badge: "NORMAL", "INSERT", "VISUAL", "EMACS"...
	virtual std::string label() const = 0;
};

class Keymap : public Module {
public:
	explicit Keymap(EditorApp& app);
	~Keymap() override;
	void init() override;

	void set_mode(KeymapMode mode);
	KeymapMode mode() const;
	bool editor_event(Document& doc, const REvent& event);
	std::string label() const;
	// the pane footer's button: "VIM · INSERT", "EMACS", "DEFAULT"
	std::string footer_label() const;

private:
	void refresh_buttons();
	Rid menu_ = R_INVALID_ID;
	std::unique_ptr<KeymapLayer> vim_, emacs_;
};

// the layers (vim.cpp, emacs.cpp)
std::unique_ptr<KeymapLayer> make_vim_layer(EditorApp& app);
std::unique_ptr<KeymapLayer> make_emacs_layer(EditorApp& app);

} // namespace ed
