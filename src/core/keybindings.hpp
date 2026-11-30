// The user's keyboard shortcuts: <config>/keybindings.json keeps only what differs
// from the defaults the commands are registered with, as command id -> list of
// combos ("Mod+Shift+P"; Mod is Cmd on macOS, Ctrl elsewhere); an empty list
// unbinds the command. Pure: no window (core/command_registry applies them).
#pragma once

#include <Raven.h>

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ed::keybindings {

using Overrides = std::map<std::string, std::vector<std::string>>;

// the canonical form of a combo: modifiers in a fixed order (Mod, Ctrl, Super, Alt, Shift)
// then the key, names as the registry reads them ("cmd+shift+p" -> "Mod+Shift+P" on macOS);
// "" when it cannot be read (an unknown key, modifiers alone)
std::string normalize(std::string_view combo);
// a key pressed with modifiers -> its combo; "" for a modifier key alone or a key with no name
std::string from_event(RKey key, Ruint modifiers);
// the modifiers held, as they show ("⌘⇧" on macOS, "Ctrl+Shift+" elsewhere): the live capture
std::string display_modifiers(Ruint modifiers);
// the same keys on this platform ("Mod+K" and "Cmd+K" on macOS)
bool same(std::string_view a, std::string_view b);
// why the system keeps a combo for itself ("⌘Q quits applications on macOS"); "" when it does not
std::string reserved(std::string_view combo);

// keybindings.json -> overrides; nullopt when it is not a JSON object. Combos that cannot be
// read are left out and named in `problems`; a string instead of a list counts as one combo.
std::optional<Overrides> parse(std::string_view json, std::vector<std::string>* problems = nullptr);
// overrides -> keybindings.json (ids sorted, one per line)
std::string serialize(const Overrides& overrides);
// <config>/keybindings.json
std::filesystem::path file();
// what the file holds: nothing when it is missing, nullopt when it is not JSON (being edited by hand)
std::optional<Overrides> load(const std::filesystem::path& path, std::vector<std::string>* problems = nullptr);
bool save(const std::filesystem::path& path, const Overrides& overrides);

// the combos in effect for a command: the user's list when there is one, else its default
std::vector<std::string> effective(std::string_view id, std::string_view default_keys, const Overrides& overrides);
// a command's group in the list: the title's "Git: ..." prefix, else its id's ("view.zen" -> "View")
std::string category(std::string_view id, std::string_view title);

} // namespace ed::keybindings
