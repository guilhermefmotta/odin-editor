// Every user-visible operation: an id (also the name of its Raven action, so
// XML buttons and menus fire it), a title for the palette, default keys.
#pragma once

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
	std::string keys; // "Mod+Shift+P": Mod is Cmd on macOS, Ctrl elsewhere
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
	// "Mod+Shift+P" -> key + modifiers; false when it cannot be read
	static bool parse(std::string_view keys, RKey& key, Ruint& modifiers);

	// binds the keys of every command as shortcuts of the window
	void register_shortcuts(Rid window) const;

private:
	static void on_action(Rid sender, const char* action, void* user_data);
	std::vector<std::unique_ptr<Command>> commands_; // stable addresses: actions point at them
};

} // namespace ed
