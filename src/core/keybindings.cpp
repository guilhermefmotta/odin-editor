#include "core/keybindings.hpp"

#include "core/command_registry.hpp"
#include "core/files.hpp"
#include "core/json.hpp"

#include <cctype>
#include <format>

namespace ed::keybindings {

namespace {

std::string lower(std::string_view text) {
	std::string out(text);
	for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	return out;
}

// "Mod+Shift++" -> "Mod", "Shift", "+" (the registry's own split)
std::vector<std::string> split(std::string_view combo) {
	std::vector<std::string> parts;
	size_t i = 0;
	while (i < combo.size()) {
		size_t end = combo.find('+', i);
		if (end == i) end = i + 1;
		if (end == std::string_view::npos) end = combo.size();
		std::string part(combo.substr(i, end - i));
		while (!part.empty() && part.front() == ' ') part.erase(part.begin());
		while (!part.empty() && part.back() == ' ') part.pop_back();
		if (!part.empty()) parts.push_back(std::move(part));
		i = end + 1;
	}
	return parts;
}

constexpr Ruint kMod = 1u << 8, kSuper = 1u << 9; // as written (Mod is the platform's own)

// a modifier's name -> its flag (R_MOD_CTRL / ALT / SHIFT, kMod, kSuper); 0 when it is not one
Ruint modifier_of(const std::string& name) {
	const std::string n = lower(name);
	if (n == "mod" || n == "cmdorctrl" || n == "commandorcontrol") return kMod;
	if (n == "shift") return R_MOD_SHIFT;
	if (n == "alt" || n == "option" || n == "opt") return R_MOD_ALT;
#ifdef __APPLE__
	if (n == "cmd" || n == "command" || n == "super" || n == "meta") return kMod;
	if (n == "ctrl" || n == "control") return R_MOD_CTRL;
#else
	if (n == "ctrl" || n == "control") return kMod;
	if (n == "cmd" || n == "command" || n == "super" || n == "meta" || n == "win") return kSuper;
#endif
	return 0;
}

std::string join(Ruint mods, const std::string& key) {
	std::string out;
	if (mods & kMod) out += "Mod+";
	if (mods & R_MOD_CTRL) out += "Ctrl+";
	if (mods & kSuper) out += "Super+";
	if (mods & R_MOD_ALT) out += "Alt+";
	if (mods & R_MOD_SHIFT) out += "Shift+";
	return out + key;
}

// the key's canonical name, any case ("enter" -> "Enter", "f5" -> "F5", "a" -> "A")
std::string key_of(const std::string& name) {
	RKey key{};
	Ruint mods = 0;
	if (CommandRegistry::parse(name, key, mods) && mods == 0) return CommandRegistry::key_name(key);
	// the named keys in another case
	for (int k = 1; k < R_KEY_COUNT; ++k) {
		const std::string n = CommandRegistry::key_name(static_cast<RKey>(k));
		if (!n.empty() && lower(n) == lower(name)) return n;
	}
	const std::string l = lower(name);
	if (l == "escape") return "Esc";
	if (l == "return") return "Enter";
	if (l == "pageup") return "PgUp";
	if (l == "pagedown") return "PgDn";
	if (l == "del") return "Delete";
	return {};
}

} // namespace

std::string normalize(std::string_view combo) {
	const std::vector<std::string> parts = split(combo);
	Ruint mods = 0;
	std::string key;
	for (const std::string& part : parts) {
		if (const Ruint m = modifier_of(part)) {
			mods |= m;
			continue;
		}
		if (!key.empty()) return {}; // two keys: not a combo the window knows (no chords)
		key = key_of(part);
		if (key.empty()) return {};
	}
	return key.empty() ? std::string() : join(mods, key);
}

std::string from_event(RKey key, Ruint modifiers) {
	switch (key) {
	case R_KEY_LEFT_SHIFT: case R_KEY_RIGHT_SHIFT: case R_KEY_LEFT_CTRL: case R_KEY_RIGHT_CTRL:
	case R_KEY_LEFT_ALT: case R_KEY_RIGHT_ALT: case R_KEY_LEFT_SUPER: case R_KEY_RIGHT_SUPER:
		return {};
	default: break;
	}
	const std::string name = CommandRegistry::key_name(key);
	if (name.empty()) return {};
	Ruint mods = modifiers & (R_MOD_SHIFT | R_MOD_ALT);
#ifdef __APPLE__
	if (modifiers & R_MOD_SUPER) mods |= kMod;
	if (modifiers & R_MOD_CTRL) mods |= R_MOD_CTRL;
#else
	if (modifiers & R_MOD_CTRL) mods |= kMod;
	if (modifiers & R_MOD_SUPER) mods |= kSuper;
#endif
	return join(mods, name);
}

std::string display_modifiers(Ruint modifiers) {
	std::string out;
#ifdef __APPLE__
	// macOS' own order
	if (modifiers & R_MOD_CTRL) out += "⌃";
	if (modifiers & R_MOD_ALT) out += "⌥";
	if (modifiers & R_MOD_SHIFT) out += "⇧";
	if (modifiers & R_MOD_SUPER) out += "⌘";
#else
	if (modifiers & R_MOD_CTRL) out += "Ctrl+";
	if (modifiers & R_MOD_SUPER) out += "Super+";
	if (modifiers & R_MOD_ALT) out += "Alt+";
	if (modifiers & R_MOD_SHIFT) out += "Shift+";
#endif
	return out;
}

bool same(std::string_view a, std::string_view b) {
	RKey ka{}, kb{};
	Ruint ma = 0, mb = 0;
	const std::string na = normalize(a), nb = normalize(b);
	if (!CommandRegistry::parse(na, ka, ma) || !CommandRegistry::parse(nb, kb, mb)) return false;
	return ka == kb && ma == mb;
}

std::string reserved(std::string_view combo) {
	RKey key{};
	Ruint mods = 0;
	if (!CommandRegistry::parse(normalize(combo), key, mods)) return {};
	const Ruint no_shift = mods & ~static_cast<Ruint>(R_MOD_SHIFT);
#ifdef __APPLE__
	if (mods == R_MOD_SUPER && key == R_KEY_Q) return "⌘Q quits applications on macOS.";
	if (no_shift == R_MOD_SUPER && key == R_KEY_TAB) return "⌘Tab switches applications on macOS: the editor never sees it.";
	if (mods == R_MOD_SUPER && key == R_KEY_SPACE) return "⌘Space opens Spotlight on macOS: the editor never sees it.";
#else
	if (mods == R_MOD_ALT && key == R_KEY_F4) return "Alt+F4 closes the window.";
	if (no_shift == R_MOD_ALT && key == R_KEY_TAB) return "Alt+Tab switches windows: the editor never sees it.";
	if (mods == (R_MOD_CTRL | R_MOD_ALT) && key == R_KEY_DELETE) return "Ctrl+Alt+Del belongs to the system: the editor never sees it.";
#endif
	return {};
}

std::optional<Overrides> parse(std::string_view json, std::vector<std::string>* problems) {
	const std::optional<Json> root = Json::parse(json);
	if (!root || !root->is_object()) return std::nullopt;
	Overrides out;
	auto bad = [&](const std::string& id, const std::string& what) {
		if (problems) problems->push_back(std::format("{}: cannot read \"{}\"", id, what));
	};
	for (const auto& [id, value] : root->members()) {
		if (id.empty()) continue;
		std::vector<std::string> combos;
		auto take = [&](const Json& v) {
			if (!v.is_string()) return bad(id, v.dump());
			const std::string combo = normalize(v.as_string());
			if (combo.empty()) return bad(id, v.as_string());
			for (const std::string& c : combos) {
				if (same(c, combo)) return; // twice the same
			}
			combos.push_back(combo);
		};
		if (value.is_string()) {
			if (!value.as_string().empty()) take(value);
		} else if (value.is_array()) {
			for (const Json& v : value.items()) take(v);
		} else if (!value.is_null()) {
			bad(id, value.dump());
			continue;
		}
		out[id] = std::move(combos); // null, "", []: unbound
	}
	return out;
}

std::string serialize(const Overrides& overrides) {
	std::string out = "{";
	bool first = true;
	for (const auto& [id, combos] : overrides) {
		out += first ? "\n" : ",\n";
		first = false;
		out += "  " + Json::quote(id) + ": [";
		for (size_t i = 0; i < combos.size(); ++i) out += (i ? ", " : "") + Json::quote(combos[i]);
		out += "]";
	}
	out += first ? "}\n" : "\n}\n";
	return out;
}

std::filesystem::path file() { return files::config_dir() / "keybindings.json"; }

std::optional<Overrides> load(const std::filesystem::path& path, std::vector<std::string>* problems) {
	std::string text;
	std::error_code error;
	if (!std::filesystem::exists(path, error) || !files::read(path, text)) return Overrides{};
	bool blank = true;
	for (char c : text) blank = blank && std::isspace(static_cast<unsigned char>(c));
	if (blank) return Overrides{};
	if (auto parsed = parse(text, problems)) return parsed;
	if (problems) problems->push_back(files::generic(path) + " is not a JSON object");
	return std::nullopt;
}

bool save(const std::filesystem::path& path, const Overrides& overrides) { return files::write(path, serialize(overrides)); }

std::vector<std::string> effective(std::string_view id, std::string_view default_keys, const Overrides& overrides) {
	if (const auto it = overrides.find(std::string(id)); it != overrides.end()) return it->second;
	if (default_keys.empty()) return {};
	return { std::string(default_keys) };
}

std::string category(std::string_view id, std::string_view title) {
	if (const size_t colon = title.find(": "); colon != std::string_view::npos && colon > 0 && colon <= 24)
		return std::string(title.substr(0, colon));
	std::string prefix(id.substr(0, id.find('.')));
	static const std::pair<const char*, const char*> named[] = {
		{ "lsp", "LSP" }, { "ai", "AI" }, { "ci", "Pipelines & MRs" }, { "mcp", "MCP" }, { "ui", "UI" },
	};
	for (const auto& [from, to] : named) {
		if (prefix == from) return to;
	}
	if (!prefix.empty()) prefix[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(prefix[0])));
	return prefix.empty() ? std::string("Other") : prefix;
}

} // namespace ed::keybindings
