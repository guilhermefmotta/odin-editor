#include "core/command_registry.hpp"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <utility>

namespace ed {

namespace {

// splits "Mod+Shift++" into "Mod", "Shift", "+"
std::vector<std::string> split_keys(std::string_view keys) {
	std::vector<std::string> parts;
	size_t i = 0;
	while (i < keys.size()) {
		size_t end = keys.find('+', i);
		if (end == i) end = i + 1; // a "+" key
		if (end == std::string_view::npos) end = keys.size();
		parts.emplace_back(keys.substr(i, end - i));
		i = end + 1;
	}
	return parts;
}

bool parse_key(const std::string& name, RKey& key) {
	static const std::pair<const char*, RKey> named[] = {
		{ "Esc", R_KEY_ESCAPE }, { "Enter", R_KEY_ENTER }, { "Tab", R_KEY_TAB }, { "Backspace", R_KEY_BACKSPACE },
		{ "Delete", R_KEY_DELETE }, { "Insert", R_KEY_INSERT }, { "Left", R_KEY_LEFT }, { "Right", R_KEY_RIGHT },
		{ "Up", R_KEY_UP }, { "Down", R_KEY_DOWN }, { "PgUp", R_KEY_PAGE_UP }, { "PgDn", R_KEY_PAGE_DOWN },
		{ "Home", R_KEY_HOME }, { "End", R_KEY_END }, { "Space", R_KEY_SPACE }, { "`", R_KEY_GRAVE },
		{ "[", R_KEY_LEFT_BRACKET }, { "]", R_KEY_RIGHT_BRACKET }, { ";", R_KEY_SEMICOLON }, { "=", R_KEY_EQUAL },
		{ "-", R_KEY_MINUS }, { "/", R_KEY_SLASH }, { ".", R_KEY_PERIOD }, { ",", R_KEY_COMMA },
		{ "\\", R_KEY_BACKSLASH }, { "'", R_KEY_APOSTROPHE }
	};
	for (const auto& [text, value] : named) {
		if (name == text) {
			key = value;
			return true;
		}
	}
	if (name.size() >= 2 && name[0] == 'F' && std::isdigit(static_cast<unsigned char>(name[1]))) {
		const int n = std::atoi(name.c_str() + 1);
		if (n >= 1 && n <= 12) {
			key = static_cast<RKey>(R_KEY_F1 + n - 1);
			return true;
		}
	}
	if (name.size() == 1) {
		const char c = static_cast<char>(std::toupper(static_cast<unsigned char>(name[0])));
		if (c >= 'A' && c <= 'Z') { key = static_cast<RKey>(R_KEY_A + (c - 'A')); return true; }
		if (c >= '0' && c <= '9') { key = static_cast<RKey>(R_KEY_0 + (c - '0')); return true; }
	}
	return false;
}

} // namespace

void CommandRegistry::add(std::string id, std::string title, std::string keys, std::function<void()> run,
	std::function<bool()> available) {
	Command* command = nullptr;
	for (auto& existing : commands_) {
		if (existing->id == id) command = existing.get();
	}
	if (!command) {
		commands_.push_back(std::make_unique<Command>());
		command = commands_.back().get();
		command->id = std::move(id);
	}
	command->title = std::move(title);
	command->keys = std::move(keys);
	command->run = std::move(run);
	command->available = std::move(available);
	Raction_bind(command->id.c_str(), &CommandRegistry::on_action, command);
}

void CommandRegistry::on_action(Rid, const char*, void* user_data) {
	const auto* command = static_cast<const Command*>(user_data);
	if (command->run) command->run();
}

const Command* CommandRegistry::find(std::string_view id) const {
	for (const auto& command : commands_) {
		if (command->id == id) return command.get();
	}
	return nullptr;
}

void CommandRegistry::run(std::string_view id) const {
	if (const Command* command = find(id); command && command->run) command->run();
}

std::string CommandRegistry::display(std::string_view keys) {
	std::string out;
	for (const std::string& part : split_keys(keys)) {
#ifdef __APPLE__
		if (part == "Mod") out += "⌘";
		else if (part == "Shift") out += "⇧";
		else if (part == "Alt") out += "⌥";
		else if (part == "Ctrl") out += "⌃";
		else out += part;
#else
		if (!out.empty()) out += '+';
		out += part == "Mod" ? "Ctrl" : part;
#endif
	}
	return out;
}

bool CommandRegistry::parse(std::string_view keys, RKey& key, Ruint& modifiers) {
	key = R_KEY_UNKNOWN;
	modifiers = 0;
	for (const std::string& part : split_keys(keys)) {
		if (part == "Mod") {
#ifdef __APPLE__
			modifiers |= R_MOD_SUPER;
#else
			modifiers |= R_MOD_CTRL;
#endif
		} else if (part == "Ctrl") modifiers |= R_MOD_CTRL;
		else if (part == "Shift") modifiers |= R_MOD_SHIFT;
		else if (part == "Alt") modifiers |= R_MOD_ALT;
		else if (part == "Cmd" || part == "Super") modifiers |= R_MOD_SUPER;
		else if (!parse_key(part, key)) return false;
	}
	return key != R_KEY_UNKNOWN;
}

void CommandRegistry::register_shortcuts(Rid window) const {
	for (const auto& command : commands_) {
		if (command->keys.empty()) continue;
		RKey key;
		Ruint modifiers;
		if (!parse(command->keys, key, modifiers)) {
			std::fprintf(stderr, "keymap: cannot read the keys \"%s\" of %s\n", command->keys.c_str(), command->id.c_str());
			continue;
		}
		Rwindow_register_shortcut(window, key, modifiers, command->id.c_str());
	}
}

} // namespace ed
