// keybindings.json and the command registry's overrides: combos read and written, conflicts,
// overrides applied, the file kept (core/keybindings, core/command_registry). No window.
#include "core/command_registry.hpp"
#include "core/files.hpp"
#include "core/keybindings.hpp"

#include <cstdio>
#include <filesystem>

namespace {

int failures = 0;

#define CHECK(condition)                                                    \
	do {                                                                    \
		if (!(condition)) {                                                 \
			std::fprintf(stderr, "%s:%d: CHECK(%s)\n", __FILE__, __LINE__, #condition); \
			++failures;                                                     \
		}                                                                   \
	} while (0)

namespace kb = ed::keybindings;

void test_normalize() {
	CHECK(kb::normalize("Mod+Shift+P") == "Mod+Shift+P");
	CHECK(kb::normalize("shift+mod+p") == "Mod+Shift+P"); // fixed order, key named as the registry does
	CHECK(kb::normalize("Alt+Shift+down") == "Alt+Shift+Down");
	CHECK(kb::normalize("Mod+enter") == "Mod+Enter");
	CHECK(kb::normalize("Mod+Return") == "Mod+Enter");
	CHECK(kb::normalize("F5") == "F5");
	CHECK(kb::normalize("Mod+\\") == "Mod+\\");
	CHECK(kb::normalize(" Mod + K ") == "Mod+K");
#ifdef __APPLE__
	CHECK(kb::normalize("Cmd+K") == "Mod+K");      // Cmd is Mod on macOS
	CHECK(kb::normalize("Ctrl+K") == "Ctrl+K");    // Control stays itself
	CHECK(kb::normalize("Option+K") == "Alt+K");
#else
	CHECK(kb::normalize("Ctrl+K") == "Mod+K");     // Ctrl is Mod elsewhere
	CHECK(kb::normalize("Cmd+K") == "Super+K");
#endif
	CHECK(kb::normalize("").empty());
	CHECK(kb::normalize("Mod+Shift").empty());  // modifiers alone
	CHECK(kb::normalize("Mod+Nope").empty());   // an unknown key
	CHECK(kb::normalize("Mod+K+J").empty());    // two keys: no chords
}

void test_events() {
#ifdef __APPLE__
	CHECK(kb::from_event(R_KEY_W, R_MOD_SUPER) == "Mod+W");
	CHECK(kb::from_event(R_KEY_W, R_MOD_CTRL) == "Ctrl+W");
	CHECK(kb::display_modifiers(R_MOD_SUPER | R_MOD_SHIFT) == "⇧⌘");
#else
	CHECK(kb::from_event(R_KEY_W, R_MOD_CTRL) == "Mod+W");
	CHECK(kb::display_modifiers(R_MOD_CTRL | R_MOD_SHIFT) == "Ctrl+Shift+");
#endif
	CHECK(kb::from_event(R_KEY_F2, 0) == "F2");
	CHECK(kb::from_event(R_KEY_LEFT_BRACKET, R_MOD_ALT | R_MOD_SHIFT) == "Alt+Shift+[");
	CHECK(kb::from_event(R_KEY_LEFT_SHIFT, R_MOD_SHIFT).empty()); // a modifier alone
	// what an event gives reads back as the same keys
	RKey key{};
	Ruint mods = 0;
	CHECK(ed::CommandRegistry::parse(kb::from_event(R_KEY_K, R_MOD_SHIFT | R_MOD_ALT), key, mods));
	CHECK(key == R_KEY_K && mods == (R_MOD_SHIFT | R_MOD_ALT));
	CHECK(ed::CommandRegistry::key_name(R_KEY_PAGE_DOWN) == "PgDn");
	CHECK(ed::CommandRegistry::key_name(R_KEY_7) == "7");
}

void test_same_and_reserved() {
	CHECK(kb::same("Mod+Shift+P", "shift+mod+p"));
	CHECK(kb::same("Shift+Alt+Down", "Alt+Shift+Down"));
	CHECK(!kb::same("Mod+P", "Mod+Shift+P"));
	CHECK(!kb::same("Mod+P", "garbage"));
#ifdef __APPLE__
	CHECK(kb::same("Cmd+P", "Mod+P"));
	CHECK(!kb::reserved("Mod+Q").empty());
	CHECK(!kb::reserved("Cmd+Tab").empty());
	CHECK(!kb::reserved("Cmd+Shift+Tab").empty());
	CHECK(kb::reserved("Alt+F4").empty());
#else
	CHECK(kb::same("Ctrl+P", "Mod+P"));
	CHECK(!kb::reserved("Alt+F4").empty());
	CHECK(!kb::reserved("Ctrl+Alt+Delete").empty());
	CHECK(!kb::reserved("Alt+Tab").empty());
	CHECK(kb::reserved("Mod+Q").empty());
#endif
	CHECK(kb::reserved("Mod+K").empty());
}

void test_json() {
	std::vector<std::string> problems;
	const auto parsed = kb::parse(R"({
		"view.zen": ["mod+alt+z", "F11", "F11"],
		"file.quit": [],
		"view.bottom": null,
		"palette.files": "Mod+E",
		"view.sidebar": ["Mod+Nope", "Mod+Alt+B"]
	})", &problems);
	CHECK(parsed.has_value());
	if (parsed) {
		const kb::Overrides& o = *parsed;
		CHECK(o.size() == 5);
		CHECK(o.at("view.zen") == (std::vector<std::string>{ "Mod+Alt+Z", "F11" })); // normalized, twice the same kept once
		CHECK(o.at("file.quit").empty());   // [] unbinds
		CHECK(o.at("view.bottom").empty()); // null too
		CHECK(o.at("palette.files") == std::vector<std::string>{ "Mod+E" }); // a string: one combo
		CHECK(o.at("view.sidebar") == std::vector<std::string>{ "Mod+Alt+B" }); // the unreadable one left out
	}
	CHECK(problems.size() == 1);
	CHECK(!kb::parse("[1, 2]").has_value());
	CHECK(!kb::parse("{ not json").has_value());
	CHECK(kb::parse("{}").has_value() && kb::parse("{}")->empty());

	// written sorted, read back the same
	kb::Overrides o{ { "view.zen", { "Mod+Alt+Z", "F11" } }, { "file.quit", {} } };
	const std::string text = kb::serialize(o);
	CHECK(text == "{\n  \"file.quit\": [],\n  \"view.zen\": [\"Mod+Alt+Z\", \"F11\"]\n}\n");
	CHECK(kb::parse(text) == o);
	CHECK(kb::serialize({}) == "{}\n");
}

void test_registry(const std::filesystem::path& dir) {
	ed::CommandRegistry r;
	int ran = 0;
	r.add("view.zen", "Toggle Zen Mode", "Mod+Alt+Z", [&] { ++ran; });
	r.add("view.bottom", "Toggle Bottom Panel", "Mod+J", [] {});
	r.add("git.blame", "Git: Toggle Blame", "", [] {});
	r.add("sidebar.old", "", "Mod+J", [] {}); // an old id without a title: not a conflict to show
	int changes = 0;
	r.on_changed([&] { ++changes; });

	CHECK(r.find("view.zen")->keys == "Mod+Alt+Z");
	CHECK(r.find("view.zen")->bindings == std::vector<std::string>{ "Mod+Alt+Z" });
	CHECK(r.find("git.blame")->bindings.empty());
	CHECK(!r.modified("view.zen"));

	// conflicts: who uses a combo, the command itself and untitled ids left out
	auto users = r.using_keys("mod+j");
	CHECK(users.size() == 1 && users[0]->id == "view.bottom");
	CHECK(r.using_keys("Mod+J", "view.bottom").empty());
	CHECK(r.using_keys("Mod+K").empty());

	// an override: in effect at once, the first one shown in menus
	r.set_bindings("git.blame", { "Mod+Alt+L", "F9" });
	CHECK(changes == 1);
	CHECK(r.modified("git.blame"));
	CHECK(r.find("git.blame")->keys == "Mod+Alt+L");
	CHECK(r.find("git.blame")->bindings.size() == 2);
	CHECK(r.using_keys("F9").size() == 1);
	CHECK(r.shortcut("git.blame") == ed::CommandRegistry::display("Mod+Alt+L"));
	CHECK(r.shortcut("nope").empty());

	// unbinding keeps an empty list (the file says [])
	r.set_bindings("view.bottom", {});
	CHECK(r.modified("view.bottom") && r.find("view.bottom")->bindings.empty() && r.find("view.bottom")->keys.empty());
	CHECK(r.using_keys("Mod+J").empty());

	// back to the default: nothing kept
	r.set_bindings("view.zen", { "alt+mod+z" });
	CHECK(!r.modified("view.zen"));

	// reset one, reset all
	r.reset("view.bottom");
	CHECK(!r.modified("view.bottom") && r.find("view.bottom")->keys == "Mod+J");
	CHECK(r.overrides().size() == 1);

	// persisted: only the overrides; read back and applied to a fresh registry
	const auto file = dir / "keybindings.json";
	CHECK(kb::save(file, r.overrides()));
	const auto loaded = kb::load(file);
	CHECK(loaded && *loaded == r.overrides());
	ed::CommandRegistry fresh;
	fresh.set_overrides(*loaded);
	fresh.add("git.blame", "Git: Toggle Blame", "", [] {}); // registered after the overrides came: they apply
	CHECK(fresh.find("git.blame")->keys == "Mod+Alt+L");

	// the AI commands were named claude.* (one engine then): a file with the old names still works
	{
		ed::CommandRegistry old;
		int ran = 0;
		old.add("ai.new", "AI: New Session", "", [&] { ++ran; });
		old.add("ai.stop", "AI: Stop Session", "", [] {});
		old.set_overrides({ { "claude.new", { "Mod+Alt+N" } }, { "claude.stop", { "Mod+1" } }, { "ai.stop", { "Mod+2" } } });
		CHECK(old.find("ai.new")->keys == "Mod+Alt+N" && old.find("claude.new") == old.find("ai.new"));
		CHECK(old.find("ai.stop")->keys == "Mod+2"); // the new name's wins
		CHECK(!old.overrides().contains("claude.new") && old.overrides().contains("ai.new"));
		old.run("claude.new");
		CHECK(ran == 1);
		CHECK(ed::CommandRegistry::canonical("claude.integration.install") == "claude.integration.install");
		CHECK(ed::CommandRegistry::canonical("claude.skills") == "ai.skills");
	}

	// the same overrides again: no change, no listener called
	const int before = changes;
	r.set_overrides(r.overrides());
	CHECK(changes == before);
	r.reset_all();
	CHECK(r.overrides().empty() && r.find("git.blame")->bindings.empty());

	// a missing file is no override; a file being edited (not JSON) is not read
	CHECK(kb::load(dir / "missing.json") && kb::load(dir / "missing.json")->empty());
	CHECK(ed::files::write(dir / "broken.json", "{ \"view.zen\": [\"Mod+"));
	CHECK(!kb::load(dir / "broken.json").has_value());

	// a command run through the registry still runs
	r.run("view.zen");
	CHECK(ran == 1);
}

void test_category() {
	CHECK(kb::category("git.blame", "Git: Toggle Blame") == "Git");
	CHECK(kb::category("view.zen", "Toggle Zen Mode") == "View");
	CHECK(kb::category("lsp.rename", "Rename Symbol") == "LSP");
}

} // namespace

int main() {
	std::filesystem::path dir = std::filesystem::temp_directory_path() / "odin_keybindings_tests";
	std::error_code error;
	std::filesystem::remove_all(dir, error);
	std::filesystem::create_directories(dir, error);
	test_normalize();
	test_events();
	test_same_and_reserved();
	test_json();
	test_registry(dir);
	test_category();
	std::filesystem::remove_all(dir, error);
	if (failures) {
		std::fprintf(stderr, "%d check(s) failed\n", failures);
		return 1;
	}
	std::printf("keybindings: all checks passed\n");
	return 0;
}
