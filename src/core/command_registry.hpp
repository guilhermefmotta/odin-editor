// Every user-visible operation: an id (also the name of its Raven action, so
// XML buttons and menus fire it), a title for the palette, default keys.
#pragma once

#include "core/keybindings.hpp"

#include <Raven.h>

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace ed {

struct Command {
	std::string id;
	std::string title;
	std::string keys; // the first shortcut in effect, "Mod+Shift+P" (Mod is Cmd on macOS, Ctrl elsewhere); "" none
	std::vector<std::string> bindings; // every shortcut in effect: the user's (keybindings.json) or the default
	std::string default_keys;          // the one it was registered with
	std::function<void()> run;
	// optional: hidden from the palette when it returns false (an LSP feature the server lacks...)
	std::function<bool()> available;
};

class CommandRegistry {
public:
	void add(std::string id, std::string title, std::string keys, std::function<void()> run,
		std::function<bool()> available = {});
	const Command* find(std::string_view id) const;
	void run(std::string_view id) const;
	const std::vector<std::unique_ptr<Command>>& all() const { return commands_; }

	// "Mod+Shift+P" -> "⌘⇧P" on macOS, "Ctrl+Shift+P" elsewhere
	static std::string display(std::string_view keys);
	// every shortcut of a command as shown, "⌘B  ⌘⇧E" ("" none)
	static std::string display_all(const Command& command);
	// "Mod+Shift+P" -> key + modifiers; false when it cannot be read
	static bool parse(std::string_view keys, RKey& key, Ruint& modifiers);
	// the name the keys use for a key ("P", "Enter", "F5", "["); "" when it has none
	static std::string key_name(RKey key);

	// Why a command cannot run now ("" when it can): a remote workspace keeps the commands that run
	// local tools on its paths (git, Claude, LSP...) off until a later phase. Checked before every run
	// (keys, XML buttons, the palette, run()); a blocked one calls on_blocked instead of running.
	static void set_gate(std::function<std::string(std::string_view id)> gate, std::function<void(const std::string& reason)> on_blocked);
	static std::string blocked(std::string_view id);
	// told the id of every command about to run (the crash reports' breadcrumbs); nullptr: none
	static void set_observer(void (*observer)(std::string_view id));

	// binds the keys of every command as shortcuts of the window; later changes rebind at once
	void register_shortcuts(Rid window);

	// the user's shortcuts (keybindings.json): replaces them all and rebinds
	void set_overrides(keybindings::Overrides overrides);
	const keybindings::Overrides& overrides() const { return overrides_; }
	bool modified(std::string_view id) const { return overrides_.find(std::string(id)) != overrides_.end(); }
	// a command's shortcuts (the default ones again: no override is kept); [] unbinds it
	void set_bindings(std::string_view id, std::vector<std::string> combos);
	void reset(std::string_view id);
	void reset_all();
	// the commands (titled ones) a combo runs, but `except`
	std::vector<const Command*> using_keys(std::string_view combo, std::string_view except = {}) const;
	// a command's first shortcut as shown ("" none or unknown): for hints and tooltips
	std::string shortcut(std::string_view id) const;
	// called after the shortcuts changed (an override, a reset, keybindings.json reloaded)
	void on_changed(std::function<void()> listener) { listeners_.push_back(std::move(listener)); }

private:
	static void on_action(Rid sender, const char* action, void* user_data);
	void apply(Command& command) const; // its bindings from its default and the overrides
	void rebind();                      // the window's shortcuts from the bindings
	void changed();
	std::vector<std::unique_ptr<Command>> commands_; // stable addresses: actions point at them
	keybindings::Overrides overrides_;
	Rid window_ = R_INVALID_ID;
	std::vector<std::pair<RKey, Ruint>> registered_;
	std::vector<std::function<void()>> listeners_;
};

} // namespace ed
