#include "app/editor_app.hpp"
#include "condense/engines.hpp"
#include "panels/claude_integration.hpp"
#include "graph/editor/graph_service.hpp"
#include "core/layout_check.hpp"
#include "browser/browser.hpp"

#include "core/appearance.hpp"
#include "core/theme_library.hpp"
#include "workspace/file_tree_view.hpp"
#include "session/approvals.hpp"
#include "inbox/inbox.hpp"
#include "board/board.hpp"
#include "board/background.hpp"
#include "activity/activity_hub.hpp"
#include "nav/places.hpp"
#include "flow/flow_center.hpp"
#include "agentmsg/agentmsg_center.hpp"
#include <ctime>
#include "routines/routine_center.hpp"
#include "engine/engine_switcher.hpp"
#include "analytics/usage_window.hpp"
#include "engine/engines_window.hpp"
#include "account/account.hpp"
#include "account/account_drawer.hpp"
#include "assistant/assistant.hpp"
#include "engine/acp_engine.hpp"
#include "engine/engine.hpp"
#include "team/team.hpp"
#include "session/question_dialog.hpp"
#include "app/editor_bridge.hpp"
#include "core/contrib_ui.hpp"
#include "app/branch_sheet.hpp"
#include "app/clone_sheet.hpp"
#include "app/theme_gallery.hpp"
#include "plugins/plugin_browse.hpp"
#include "app/crash_sheet.hpp"
#include "core/crash.hpp"
#include "core/crash_upload.hpp"
#include "core/log.hpp"

#include "app/layout.hpp"
#include "app/session.hpp"
#include "app/status_bar.hpp"
#include "app/menu_bar.hpp"
#include "core/power.hpp"
#include "session/agent_view.hpp"
#include "session/chat_view.hpp"
#include "git/diff_view.hpp"
#include "session/sessions.hpp"
#include "plan/plan_center.hpp"
#include "plugins/plugin_manager.hpp"
#include "session/session_workspace.hpp"
#include "app/shortcuts_page.hpp"
#include "core/draggable.hpp"
#include "core/modal_panel.hpp"
#include "core/assets.hpp"
#include "core/environment.hpp"
#include "core/files.hpp"
#include "core/process.hpp"
#include "core/toml_edit.hpp"
#include "core/profile.hpp"
#include "core/raven.hpp"
#include "core/keybindings.hpp"
#include "core/toast.hpp"
#include "debug/debugger.hpp"
#include "ci/ci_center.hpp"
#include "run/containers_center.hpp"
#include "hub/hub.hpp"
#include "run/run_center.hpp"
#include "editor/document_manager.hpp"
#include "editor/keymap.hpp"
#include "features/find_widget.hpp"
#include "features/global_search.hpp"
#include "features/outline.hpp"
#include "features/palette.hpp"
#include "git/git.hpp"
#include "lsp/lsp_manager.hpp"
#include "panels/panels.hpp"
#include "plugins/host_client.hpp"
#include "terminal/terminal_panel.hpp"
#include "workspace/conflict_resolver.hpp"
#include "workspace/conflict_sheet.hpp"
#include "workspace/explorer.hpp"
#include "workspace/workspace.hpp"
#include "workspace/workspace_changes.hpp"
#include "workspace/claims_center.hpp"
#include "plugins/plugin_ai.hpp"
#include "workspace/workspace_review.hpp"
#include "workspace/workspace_start.hpp"
#include "workspace/workspace_manager.hpp"
#include "workspace/workspace_board.hpp"
#include "workspace/workspaces_panel.hpp"
#include "remote/remote_ui.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <typeinfo>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace ed {

namespace {

// [ui] scale written on a first run on a 1x screen
constexpr double kLowDpiScale = 1.15;

void on_raven_error(RError code, RSeverity severity, const char* detail) {
	std::fprintf(stderr, "[Raven] %s (%s): %s\n", Rerror_to_string(code), Rseverity_to_string(severity), detail);
	const std::string line = std::string("Raven: ") + Rerror_to_string(code) + ": " + (detail ? detail : "");
	if (severity == R_SEVERITY_FATAL) crash::note_fatal(line); // a report, in case the process does not survive it
	else log::write(severity == R_SEVERITY_ERROR ? log::Level::Error : log::Level::Warn, line);
}

} // namespace

EditorApp::EditorApp() = default;
EditorApp::~EditorApp() = default;

Rid EditorApp::widget(const char* name) const { return find_widget(window_, name); }

void EditorApp::status(const std::string& text) {
	if (status_bar_) status_bar_->set_message(text);
}

void EditorApp::reload_keybindings(bool report) {
	std::vector<std::string> problems;
	std::optional<keybindings::Overrides> loaded = keybindings::load(keybindings::file(), &problems);
	for (const std::string& p : problems) {
		std::fprintf(stderr, "keybindings: %s\n", p.c_str());
		log::warn("keybindings: " + p);
	}
	if (report && !problems.empty()) status("keybindings.json: {}", problems.front());
	if (loaded) commands_.set_overrides(std::move(*loaded));
}

void EditorApp::refresh_shortcut_hints() {
	if (window_ == R_INVALID_ID) return;
	auto keys = [this](const char* id, const char* fallback) {
		const Command* c = commands_.find(id);
		return c ? (c->keys.empty() ? std::string() : CommandRegistry::display(c->keys)) : CommandRegistry::display(fallback);
	};
	auto set_keycap = [this](const char* name, const std::string& text) {
		const Rid label = find_widget(window_, name);
		if (label == R_INVALID_ID) return;
		set_text(label, text);
		set_visible(label, !text.empty());
	};
	set_keycap("header.quick.keys", keys("palette.quick", "Mod+K"));
	set_keycap("gsearch.keys", keys("search.show", "Mod+Shift+F"));
	// the buttons that run a command and name its keys at the end of their tooltip
	std::vector<Rid> stack{ Rwindow_get_content(window_) };
	while (!stack.empty()) {
		const Rid w = stack.back();
		stack.pop_back();
		if (w == R_INVALID_ID) continue;
		for (int i = 0, n = Rwidget_get_child_count(w); i < n; ++i) stack.push_back(Rwidget_get_child(w, i));
		const char* action = Rwidget_get_action(w);
		const char* tip = Rwidget_get_tooltip(w);
		if (!action || !*action || !tip || !*tip) continue;
		const Command* command = commands_.find(action);
		if (!command) continue;
		std::string base;
		if (auto it = tooltip_bases_.find(w); it != tooltip_bases_.end() && it->second.second == tip) {
			base = it->second.first;
		} else {
			// "Toggle Explorer (Mod+B)": the part in parentheses names the command's default keys
			const std::string_view t(tip);
			const size_t open = t.rfind(" (");
			if (open == std::string_view::npos || t.back() != ')') continue;
			const std::string_view inner = t.substr(open + 2, t.size() - open - 3);
			if (!keybindings::same(inner, command->default_keys) && inner != CommandRegistry::display(command->default_keys)) continue;
			base = std::string(t.substr(0, open));
		}
		const std::string shown = command->keys.empty() ? base : base + " (" + CommandRegistry::display(command->keys) + ")";
		Rwidget_set_tooltip(w, shown.c_str());
		tooltip_bases_[w] = { base, shown };
	}
}

void EditorApp::refresh_chrome() {
	if (status_bar_) status_bar_->refresh();
	// the toolbar's inspector badge follows the session in front (another session's tab: its counts)
	if (sessions_) {
		if (session::AgentView* v = sessions_->focus_view()) v->update_inspector(false);
		else set_visible(widget("header.inspector.badge"), false);
		sessions_->sync_presence(); // the team's presence: the session now in front (none: idle)
	}
	if (places_) places_->observe(); // the recent places, Back / Forward (src/nav)
}

void EditorApp::quit() {
	session_->save();
	// the workspace's session tabs as they are, before closing the editor tabs brings a session in front
	workspaces_->capture_for_quit(true);
	if (!docs_->close_all()) {
		workspaces_->capture_for_quit(false);
		return;
	}
	quit_saved_ = true;
	Rquit(0);
}

void EditorApp::find_paths() {
	const fs::path exe = files::executable_dir();
	std::error_code error;
#ifdef EDITOR_UI_DIR
	// Debug builds read the interface from the source tree: saving it reloads the window
	if (fs::is_directory(EDITOR_UI_DIR, error)) {
		ui_dir_ = EDITOR_UI_DIR;
		return;
	}
#endif
	// the copy compiled into the executable, mounted where a ui/ folder beside it would be
	ui_dir_ = exe / "ui";
	embedded_ui_ = true; // mounted once Raven runs
}

std::string EditorApp::use_theme(const std::string& name) {
	const std::string resolved = appearance::resolve_theme(name, config_.theme_light, config_.theme_dark);
	if (!Rtheme_use(resolved.c_str())) Rtheme_use("MidnightCupertino");
	if (ui_font_ != R_INVALID_ID) Rtheme_set_font(ui_font_);
	const bool changed = !applied_theme_.empty() && applied_theme_ != resolved;
	applied_theme_ = resolved;
	if (changed) {
		FileTreeView::restyle_all(); // the folders take the new accent
		if (docs_) docs_->restyle_tabs(); // the tabs' kind words
	}
	if (window_ != R_INVALID_ID) Rwindow_request_redraw(window_);
	return resolved;
}

void EditorApp::test_accessibility() {
	int seen = 0, unnamed = 0;
	std::function<void(Rid)> walk = [&](Rid w) {
		if (w == R_INVALID_ID || Rwidget_get_visibility(w) != R_VISIBLE) return;
		const RAccessibleRole role = Rwidget_get_accessible_role(w);
		const bool control = role == R_ROLE_BUTTON || role == R_ROLE_TOGGLE_BUTTON || role == R_ROLE_CHECKBOX || role == R_ROLE_TEXT_FIELD ||
			role == R_ROLE_COMBO_BOX || role == R_ROLE_SLIDER || role == R_ROLE_DOCUMENT || role == R_ROLE_CANVAS;
		if (control) {
			++seen;
			const char* name = Rwidget_get_accessible_name(w);
			// a name of signs only ("\xE2\x8B\xAF") says nothing either
			bool word = false;
			for (const char* c = name ? name : ""; *c; ++c) word = word || std::isalnum(static_cast<unsigned char>(*c));
			if (!word) {
				++unnamed;
				std::string path;
				for (Rid p = w; p != R_INVALID_ID && path.size() < 120; p = Rwidget_get_parent(p))
					if (const char* n = Rwidget_get_name(p); n && *n) path += std::string(path.empty() ? "" : " < ") + n;
				std::fprintf(stderr, "a11y:unnamed role=%x \"%s\" in %s\n", static_cast<int>(role), name ? name : "", path.c_str());
			}
		}
		for (int i = 0, n = Rwidget_get_child_count(w); i < n; ++i) walk(Rwidget_get_child(w, i));
	};
	for (Rid top : { Rwindow_get_content(window_) }) walk(top);
	std::fprintf(stderr, "a11y:dump controls=%d unnamed=%d\n", seen, unnamed);
}

void EditorApp::follow_system_accessibility(bool start) {
	RAccessibilitySettings system{};
	Raccessibility_get_system_settings(&system);
	Raccessibility_set_reduce_motion(system.reduce_motion);
	Raccessibility_set_focus_always_visible(system.high_contrast);
	const bool solid = appearance::reduce_transparency();
	const bool changed = high_contrast_ != (system.high_contrast != 0) || solid_ != solid;
	solid_ = solid;
	high_contrast_ = system.high_contrast != 0;
	if (!changed || start) return;
	themes::load_all(ui_dir_); // the same themes, with more contrast or without
	use_theme(config_.theme);
}

void EditorApp::follow_system_appearance() {
	// a theme that follows the system: checked when the window comes back to the front (no polling)
	const std::string& t = config_.theme;
	if (!(t.empty() || t == "System" || t == "system" || t == "Auto")) return;
	if (appearance::resolve_theme(t, config_.theme_light, config_.theme_dark) != applied_theme_) use_theme(t);
}

void EditorApp::load_theme_and_fonts() {
	// the editor's themes: the macOS-style originals, the bundled VS Code ones, the user's (<config>/themes;
	// Settings › Appearance lists them by title, with Raven's own looks)
	follow_system_accessibility(true);
	const bool loaded = themes::load_all(ui_dir_);
	// the interface in the system's own font (San Francisco, Segoe UI Variable), as macOS apps are
	ui_font_ = appearance::system_ui_font();
	// no system font found (a Linux without Adwaita / Cantarell / Ubuntu / DejaVu): Inter, bundled (SIL OFL, ui/fonts/Inter-OFL.txt)
	if (ui_font_ == R_INVALID_ID) {
		if (const fs::path inter = ui_dir_ / "fonts" / "Inter-Regular.ttf"; assets::exists(inter))
			ui_font_ = Rfont_create_from_file(files::generic(inter).c_str());
	}
	if (loaded) use_theme(config_.theme);

	// the code font: [font] path when set, else Fira Code (compiled into the executable)
	std::vector<fs::path> candidates;
	if (!config_.font_path.empty()) candidates.emplace_back(config_.font_path);
	candidates.push_back(ui_dir_ / "fonts" / "FiraCode-Regular.ttf");
	std::error_code error;
	for (const auto& path : candidates) {
		if (!assets::exists(path)) continue;
		code_font_ = Rfont_create_from_file(files::generic(path).c_str());
		if (code_font_ != R_INVALID_ID) break;
	}
	if (code_font_ == R_INVALID_ID) code_font_ = Rfont_get_monospace();
	apply_ligatures(code_font_, config_.ligatures);

	// color emoji (bundled Twemoji, COLR): first after the UI and code fonts, the symbols after it
	Rid emoji = R_INVALID_ID;
	if (const fs::path twemoji = ui_dir_ / "fonts" / "Twemoji.Mozilla.ttf"; assets::exists(twemoji))
		emoji = Rfont_create_from_file(files::generic(twemoji).c_str());
	if (emoji != R_INVALID_ID) {
		Rfont_set_fallback(Rfont_get_default(), emoji);
		if (code_font_ != Rfont_get_default()) Rfont_set_fallback(code_font_, emoji);
		// the system's interface font (San Francisco, Segoe UI) shows the same emoji
		if (ui_font_ != R_INVALID_ID) Rfont_set_fallback(ui_font_, emoji);
	}

	// symbols missing from the UI and code fonts (⌘ ⇧ ⌥ ↵ ↑↓ …)
	const fs::path symbols[] = {
#ifdef __APPLE__
		"/System/Library/Fonts/Apple Symbols.ttf", "/System/Library/Fonts/Supplemental/Arial Unicode.ttf",
#elif defined(_WIN32)
		"C:/Windows/Fonts/seguisym.ttf",
#else
		"/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/TTF/DejaVuSans.ttf",
		"/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf",
#endif
	};
	for (const auto& path : symbols) {
		if (!fs::exists(path, error)) continue;
		const Rid fallback = Rfont_create_from_file(files::generic(path).c_str());
		if (fallback == R_INVALID_ID) continue;
		if (emoji != R_INVALID_ID) Rfont_set_fallback(emoji, fallback); // after the emoji
		else {
			Rfont_set_fallback(Rfont_get_default(), fallback);
			if (code_font_ != Rfont_get_default()) Rfont_set_fallback(code_font_, fallback);
			if (ui_font_ != R_INVALID_ID) Rfont_set_fallback(ui_font_, fallback);
		}
		break;
	}

	icons_.load(ui_dir_ / "icons");
	session::ChatView::set_icons(&icons_);
}

void EditorApp::register_commands() {
	// (an old id: the Claude sessions modal)
	commands_.add("ai.activity", "", "", [this] { layout_->open_panel(ToolPanel::Claude); });
	commands_.add("file.quit", "Exit", "Mod+Q", [this] { quit(); });
	commands_.add("settings.open", "Settings...", "Mod+,", [this] { layout_->open_settings(); });
	// debug (EDITOR_RUN "debug:overlaps"): texts drawn over one another at the current scale, on stderr
	commands_.add("debug:overlaps", "", "", [this] { layout_check::overlaps(window_); });
	commands_.add("settings.file", "Open Settings File (editor.toml)", "", [this] {
		Config::write_default(config_);
		docs_->open(Config::user_file());
	});
}

int EditorApp::on_close(Rid, void* user_data) {
	auto* self = static_cast<EditorApp*>(user_data);
	self->session_->save();
	self->workspaces_->capture_for_quit(true); // (as quit())
	if (!self->docs_->close_all()) {
		self->workspaces_->capture_for_quit(false);
		return R_FALSE;
	}
	self->quit_saved_ = true;
	Rquit(0);
	return R_TRUE;
}

int EditorApp::on_drop(Rid, const RDropEvent* event, void* user_data) {
	auto* self = static_cast<EditorApp*>(user_data);
	if (event->phase != R_DROP_DROPPED) return event->path_count > 0 ? R_TRUE : R_FALSE;
	std::error_code error;
	for (int i = 0; i < event->path_count; ++i) {
		const fs::path path = event->paths[i];
		if (fs::is_directory(path, error) || WorkspaceFile::is_workspace_file(path)) self->workspace_->open_folder(path);
		else self->docs_->open(path);
	}
	return R_TRUE;
}

// Once per drawn frame; frames happen only on events, so this costs nothing at rest.
// macOS gives arrows, Home/End, F-keys... a character in the private use area
// (NSUpArrowFunctionKey = U+F700...) and Raven passes it on as typed text: text
// fields would insert it.
int EditorApp::on_window_event(Rid window, const REvent* event, void* user_data) {
	if (ShortcutsPage::on_window_event(*event)) return R_TRUE; // Settings > Keyboard Shortcuts takes the keys pressed
	if (Draggable::on_window_event(*event)) return R_TRUE; // a panel dragged by its header
	if (ModalPanel::on_window_event(window, *event)) return R_TRUE; // resizing, Esc, a click outside
	if (Places::on_window_event(window, *event)) return R_TRUE; // Back / Forward before a text field eats the keys (src/nav)
	// Cmd / Ctrl held over a word: it shows as a link (Mod+click goes to its definition)
	if (auto* app = static_cast<EditorApp*>(user_data); app && app->docs_) app->docs_->link_hover(*event);
	if (event->type != R_EVENT_TEXT) return R_FALSE;
	const unsigned cp = event->codepoint;
	return cp >= 0xF700 && cp <= 0xF8FF ? R_TRUE : R_FALSE;
}

void EditorApp::on_frame(double, void* user_data) {
	auto* app = static_cast<EditorApp*>(user_data);
	if (profile::enabled()) {
		static int frames = 0;
		if (++frames == 1) profile::mark("first frame");
		else if (std::getenv("EDITOR_PROFILE_FRAMES")) profile::mark("frame"); // idle: should stay silent
	}
	app->status_bar_->refresh_position();
	app->explorer_->refit(); // labels fitted to the sidebar's width (cheap when it did not change)
	app->sessions_->refit();
	// back from another program: what it changed on disk shows up (no polling)
	const bool active = Rwindow_is_active(app->window_) != 0;
	if (active && !app->window_active_) {
		app->follow_system_accessibility(false);
		app->follow_system_appearance();
		app->workspaces_->sync(); // what another window made or changed in workspaces.json
		app->workspace_changes_->reload_changed(); // and in the change ledgers (a workspace sharing a folder)
		app->docs_->reload_changed();
		app->git_->refresh();
		if (app->panels_) app->panels_->refresh_all(); // panels whose folder could not be watched
	}
	app->window_active_ = active;
}

// the window as it is now, as a PPM (EDITOR_CAPTURE, "shot:<path>" in EDITOR_RUN)
void EditorApp::save_capture(const std::string& path) {
	int width = 0, height = 0;
	if (uint8_t* pixels = Rwindow_capture(window_, &width, &height)) {
		if (FILE* file = std::fopen(path.c_str(), "wb")) {
			std::fprintf(file, "P6\n%d %d\n255\n", width, height);
			// (where the window shows the desktop, a mid gray stands for it; EDITOR_CAPTURE_BACKDROP=RRGGBB: that
			// color instead, the system's material for screenshots)
			unsigned backdrop[3] = { 128, 128, 128 };
			if (const char* hex = std::getenv("EDITOR_CAPTURE_BACKDROP"); hex && std::strlen(hex) >= 6) {
				const unsigned long rgb = std::strtoul(hex + (hex[0] == '#' ? 1 : 0), nullptr, 16);
				backdrop[0] = (rgb >> 16) & 0xFF; backdrop[1] = (rgb >> 8) & 0xFF; backdrop[2] = rgb & 0xFF;
			}
			for (int p = 0; p < width * height; ++p) {
				uint8_t* c = pixels + p * 4;
				for (int k = 0; k < 3; ++k) c[k] = static_cast<uint8_t>(std::min(255u, c[k] + (255u - c[3]) * backdrop[k] / 255u));
				std::fwrite(c, 1, 3, file);
			}
			std::fclose(file);
		}
		Rpixels_free(pixels);
	}
}

// EDITOR_FRAMES=N [EDITOR_CAPTURE=shot.ppm]: renders N frames, saves the last, exits (CI, screenshots).
int EditorApp::run_automated(int frames) {
	// EDITOR_RUN="cmd.a,cmd.b": commands run halfway through (tests drive the UI this way);
	// "wait" in the list holds the rest back 30 frames (for what loads asynchronously),
	// "type:text" types into the focused field, "key:Enter" presses a key, "move:x:y" / "down" / "up" drive the mouse
	const char* run = std::getenv("EDITOR_RUN");
	std::string_view list = run ? std::string_view(run) : std::string_view();
	int next_run = frames / 2;
	// "pause:ms" holds the list and the frame count for that long in real time (what other programs or
	// the network do meanwhile: remote tests change files on the "remote" and wait for the push)
	auto pause_until = std::chrono::steady_clock::now();
	for (int i = 0; i < frames && Ris_running(); ++i) {
		if (wait_flows_ && flows_->test_idle()) {
			wait_flows_ = false;
			pause_until = std::chrono::steady_clock::now();
			std::fprintf(stderr, "[test] flows idle\n");
		}
		if (std::chrono::steady_clock::now() < pause_until) {
			Rwindow_request_redraw(window_);
			Rwait_frame(0.02);
			--i;
			continue;
		}
		while (!list.empty() && i >= next_run && std::chrono::steady_clock::now() >= pause_until) {
			const size_t comma = list.find(',');
			const std::string_view command = list.substr(0, comma);
			list = comma == std::string_view::npos ? std::string_view() : list.substr(comma + 1);
			if (command == "wait") next_run = i + 30;
			else if (command.starts_with("pause:")) pause_until = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::atoi(std::string(command.substr(6)).c_str()));
			else if (command.starts_with("type:")) Rwindow_inject_text(window_, std::string(command.substr(5)).c_str()); // into the focused field
			else if (command.starts_with("move:")) { // move:x:y, the pointer in window units
				const std::string args(command.substr(5));
				const size_t colon = args.find(':');
				Rwindow_inject_mouse_move(window_, std::strtof(args.c_str(), nullptr),
					colon == std::string::npos ? 0.0f : std::strtof(args.c_str() + colon + 1, nullptr));
			} else if (command == "down" || command == "up") Rwindow_inject_mouse_button(window_, R_MOUSE_LEFT, command == "down");
			else if (command == "rdown" || command == "rup") Rwindow_inject_mouse_button(window_, R_MOUSE_RIGHT, command == "rdown");
			else if (command.starts_with("wheel:")) { // wheel:-3, wheel:-3x40 (40 frames in a row, one notch each)
				const std::string args(command.substr(6));
				const size_t times = args.find('x');
				wheel_ = std::strtof(args.c_str(), nullptr);
				wheel_frames_ = times == std::string::npos ? 1 : std::atoi(args.c_str() + times + 1);
			}
			else if (command == "stats") frame_samples_.clear(); // the frame timings from here on
			// contributed items, commands with args, run-time MCP tools, Settings › Plugins (core/contrib_ui.hpp)
			else if ((command.starts_with("contrib:") || command.starts_with("cmd:") || command.starts_with("mcp:") ||
						 command.starts_with("settings-plugins:")) && contrib_ui_->test(std::string(command))) {}
			else if (command.starts_with("flowwait:")) { // flowwait:<s>: holds the list until the flows / delegations are over (at most s)
				pause_until = std::chrono::steady_clock::now() + std::chrono::seconds(std::atoi(std::string(command.substr(9)).c_str()));
				wait_flows_ = true;
			}
			else if (command.starts_with("shot:")) save_capture(std::string(command.substr(5))); // a capture now (several in one run)
			else if (command.starts_with("themes:")) theme_gallery_->test(std::string(command.substr(7))); // themes:search:<q>, select:<n>, install:<ns.name>[/<label>], import:<path>, system, dump
			else if (command.starts_with("market:")) plugin_browse_->test(std::string(command.substr(7))); // Plugins › Browse: open, search:<q>, select:<id>, install:<id>, approve, trust, updateall, uninstall:<id>, index:<url>, dump
			else if (command.starts_with("theme:")) { // theme:<name or title>, used and remembered (screenshots)
				const themes::Info* t = themes::find(command.substr(6));
				theme_gallery_->use(t ? t->name : std::string(command.substr(6)));
			}
			else if (command == "menubar:dump") std::fprintf(stderr, "menubar: %s", menu_bar_->dump().c_str());
			else if (command.starts_with("settings:")) layout_->open_settings(std::atoi(std::string(command.substr(9)).c_str())); // a page of Settings (screenshots)
			else if (command.starts_with("remote:")) remote_->test(std::string(command.substr(7))); // remote:connect:host, remote:open:ssh://host/path...
			else if (command.starts_with("open:")) workspace_->open_folder(std::string(command.substr(5))); // another workspace
			else if (command.starts_with("addfolder:")) workspace_->add_folder(std::string(command.substr(10)));
			else if (command.starts_with("file:")) docs_->open(std::string(command.substr(5)));
			else if (command.starts_with("cursor:")) { // cursor:line:column (1-based), the caret of the current document
				const std::string args(command.substr(7));
				const size_t colon = args.find(':');
				if (Document* doc = docs_->current())
					doc->set_cursor({ std::max(0, std::atoi(args.c_str()) - 1), colon == std::string::npos ? 0 : std::max(0, std::atoi(args.c_str() + colon + 1) - 1) });
			}
			else if (command.starts_with("select:")) { // select:<from>:<to> (1-based), whole lines of the current document
				const std::string args(command.substr(7));
				const size_t colon = args.find(':');
				if (Document* doc = docs_->current(); doc && colon != std::string::npos)
					doc->select({ std::max(0, std::atoi(args.c_str()) - 1), 0 }, { std::max(0, std::atoi(args.c_str() + colon + 1)), 0 });
			}
			else if (command == "a11y:dump") test_accessibility(); // the controls a screen reader cannot name
			else if (command.starts_with("a11y:tab:")) { // Tab pressed n times: where the keyboard goes
				for (int i = 0, n = std::atoi(std::string(command.substr(9)).c_str()); i < n; ++i) {
					Rwindow_inject_key(window_, R_KEY_TAB, R_TRUE, 0);
					Rwindow_inject_key(window_, R_KEY_TAB, R_FALSE, 0);
					const Rid at = Rwindow_get_focused_widget(window_);
					const char* name = at != R_INVALID_ID ? Rwidget_get_accessible_name(at) : nullptr;
					std::fprintf(stderr, "a11y:tab %d type=%d \"%s\"\n", i + 1, at != R_INVALID_ID ? static_cast<int>(Rwidget_get_type(at)) : -1, name ? name : "");
				}
			}
			else if (command == "aidiff") { // everything the session in front changed, in one diff
				if (session::AgentView* v = sessions_->focus_view()) v->show_ai_all();
			}
			else if (command == "codemenu") docs_->test_context_menu(); // the code's right-click menu, open
			else if (command.starts_with("diff:")) git_->diffs().test(std::string(command.substr(5))); // the diff in front: accept, reject, ask, next, unified, dump
			else if (command.starts_with("drop:")) sessions_->drop_files({ fs::path(std::string(command.substr(5))) }); // a file dropped on the agent tab
			else if (command.starts_with("assistant:")) assistant_->ask(std::string(command.substr(10))); // a message to the Odin Assistant (tests)
			else if (command.starts_with("ascard:")) assistant_->test(std::string(command.substr(7))); // the assistant's newest card: apply, cancel, undo, dump
			else if (command == "explorer:dump") explorer_->test_dump(); // the FILE EXPLORER's top rows
			else if (command.starts_with("files:")) explorer_->files_test(std::string(command.substr(6))); // the Files modal: show, hide, dump, filter:<t>, select:<n>, open:<n>, reveal:<path>
			else if (command.starts_with("treeselect:")) { // treeselect:a|b, FILE EXPLORER rows selected (several: what Mod+click does)
				std::vector<std::string> keys;
				std::string_view rest = command.substr(11);
				while (!rest.empty()) {
					const size_t bar = rest.find('|');
					keys.emplace_back(rest.substr(0, bar));
					rest = bar == std::string_view::npos ? std::string_view() : rest.substr(bar + 1);
				}
				explorer_->select_rows(keys);
			}
			else if (command.starts_with("clip:")) { // clip:text, a clip saved in the session in front (tests)
				const session::AgentView* v = sessions_->focus_view();
				if (v) sessions_->save_clip(v->key(), -1, std::string(command.substr(5)), "Maestro", "\xF0\x9F\xA6\x89");
			}
			else if (command.starts_with("size:")) {
				// size:w:h — the window's size (captures at other widths)
				const std::string arg(command.substr(5));
				const size_t c = arg.find(':');
				if (c != std::string::npos) Rwindow_set_size(window_, std::stoi(arg.substr(0, c)), std::stoi(arg.substr(c + 1)));
			}
			else if (command.starts_with("osdrop:")) {
				// osdrop:x:y:path — a drop from another application, through the window as the system sends it
				const std::string arg(command.substr(7));
				const size_t a = arg.find(':'), b = a == std::string::npos ? a : arg.find(':', a + 1);
				if (b != std::string::npos) {
					const float x = std::stof(arg.substr(0, a)), y = std::stof(arg.substr(a + 1, b - a - 1));
					const std::string path = arg.substr(b + 1);
					const char* paths[] = { path.c_str() };
					const int over = Rwindow_inject_drag(window_, x, y, R_TRUE);
					const int taken = Rwindow_inject_drop(window_, x, y, paths, 1, nullptr);
					std::fprintf(stderr, "osdrop %.0f,%.0f drag=%d drop=%d\n", x, y, over, taken);
				}
			}
			else if (command.starts_with("sess:")) { // the session in front: say:<text>, menu, kill, restart, stop, pending, diagnose, queue:send|cancel, bottom, top, dump
				if (session::AgentView* v = sessions_->focus_view()) v->test_session(std::string(command.substr(5)));
				else std::fprintf(stderr, "sess: no session in front\n");
			}
			else if (command.starts_with("lane:")) { // the engines of the session in front: add:|primary:|remove:<engine>, send:<e1+e2>:<text>, dump
				if (session::AgentView* v = sessions_->focus_view()) v->test_lane(std::string(command.substr(5)));
				else std::fprintf(stderr, "lane: no session in front\n");
			}
			else if (command == "stall:resume" || command == "stall:stop") { // the stall notice's buttons (tests)
				if (session::AgentView* v = sessions_->focus_view()) command == "stall:stop" ? v->stop_stalled() : v->resume_stalled();
			}
			else if (command == "limit:resume" || command == "limit:cancel" || command == "limit:state") { // the usage-limit card (tests)
				if (session::AgentView* v = sessions_->focus_view()) {
					if (command == "limit:resume") v->resume_after_limit(false);
					else if (command == "limit:cancel") v->cancel_auto_resume();
					else std::fprintf(stderr, "limit:state paused=%d label=\"%s\" resume_at=%lld\n", v->paused() ? 1 : 0, v->paused_label().c_str(),
						static_cast<long long>(v->resume_at()));
				}
			}
			else if (command == "ctx-menu") { // the session in front: its context meter's menu (screenshots)
				if (session::AgentView* v = sessions_->focus_view()) v->choose_context();
			}
			else if (command == "ctx-edit") { // the session in front: its Edit Context modal (tests, screenshots)
				if (session::AgentView* v = sessions_->focus_view()) v->edit_context();
			}
			else if (command.starts_with("plugins:")) plugins_->test(std::string(command.substr(8))); // install:<path>, url:<url>, list, enable:<id>, disable:<id>, uninstall:<id>, ask:<path>, approve, cancel, open, close, browse, select:<n>, palette:<t>, snippet:<id>, dump; the plugin host's: dev:<folder>, log, invoke:<cmd>[:k=v;..], event:<kind>, killhost, restart, pick:<n>, input:<t>, modal:<b>
			else if (command.starts_with("plan:")) plans_->test(std::string(command.substr(5))); // Plan Review: open, grill, ask:<text>, edit:<text>, save, close, approve, dump... (src/plan)
			else if (command.starts_with("ctx-edit:")) { // ctx-edit:drop:<n> / note:<text> / rewind:<n> / apply / dump... (session/context_editor)
				if (session::AgentView* v = sessions_->focus_view()) v->test_context_edit(std::string(command.substr(9)));
			}
			else if (command.starts_with("mt:")) sessions_->test_multitask(std::string(command.substr(3))); // multitasking (M1): dump, open:<title>, needs
			else if (command.starts_with("opensession:")) sessions_->open_session(std::string(command.substr(12))); // a session of the lists by its key, opened (tests)
			else if (command.starts_with("sessbench:")) sessions_->bench_activity(std::max(1, std::atoi(std::string(command.substr(10)).c_str()))); // WORKSPACES rows' activity, before / now (benchmark)
			else if (command.starts_with("sessionremove:")) sessions_->delete_record(std::string(command.substr(14))); // "Remove from Odin" without its dialog (tests)
			else if (command.starts_with("session:")) sessions_->focus_session(std::string(command.substr(8)), workspace_->current_root()); // a session of Claude Code's history, opened (benchmarks)
			else if (command == "skillsheet") { // the focused session's first skill, in its sheet (tests, screenshots)
				if (session::AgentView* v = sessions_->focus_view()) v->open_first_skill();
			}
			else if (command.starts_with("chatfind:")) { // chatfind:text, the focused chat's first match selected (tests)
				if (session::AgentView* v = sessions_->focus_view()) v->test_find(std::string(command.substr(9)));
			}
			else if (command == "subagent") { // the focused session's first agent, in its viewer (tests)
				if (session::AgentView* v = sessions_->focus_view()) v->open_first_agent();
			}
			else if (command.starts_with("answer:")) bridge_->answer_question(std::string(command.substr(7))); // Claude's ask_user dialog
			else if (command.starts_with("ask:")) session::QuestionDialog::answer_open(std::string(command.substr(4))); // Claude's AskUserQuestion dialog
			else if (command == "decline") bridge_->answer_question({}, true);
			else if (command == "changes:expand") { // every folder of the changes trees open (tests)
				if (session::AgentView* v = sessions_->focus_view()) v->expand_changes();
			} else if (command.starts_with("stoptask:")) { // a background task's ✕ (tests)
				if (session::AgentView* v = sessions_->focus_view()) v->stop_task(std::string(command.substr(9)));
			}
			else if (command.starts_with("routine:")) routines_->run_now(std::string(command.substr(8))); // a routine run now (tests)
			else if (command.starts_with("browser:")) browser_->test(std::string(command.substr(8))); // browser:open:URL, browser:session:URL, browser:hover:SEL, browser:pick:SEL, browser:device:mobile
			else if (command.starts_with("signal:")) { // an event, as a source emits it (tests); "@ws<i>": the first session tab of workspace i
				std::string spec(command.substr(7));
				for (size_t at = spec.find("@ws"); at != std::string::npos; at = spec.find("@ws", at)) {
					size_t end = at + 3;
					while (end < spec.size() && std::isdigit(static_cast<unsigned char>(spec[end]))) ++end;
					const size_t i = static_cast<size_t>(std::atoi(spec.c_str() + at + 3));
					const auto& items = workspaces_->list().items;
					const std::string key = i < items.size() && !items[i].sessions.empty() ? items[i].sessions.front() : std::string();
					spec.replace(at, end - at, key);
					at += key.size();
				}
				RoutineCenter::test_signal(spec);
			}
			else if (command.starts_with("bg:")) background_->test(std::string(command.substr(3))); // the Background drawer: open, select:n, dump
			else if (command.starts_with("places:")) places_->test(std::string(command.substr(7))); // recent places, switcher, back / forward (src/nav): dump, switcher[:quick], step, release, filter:<t>, enter, back, forward, chat, bench:<n>
			else if (command.starts_with("activity:")) activity_->test(std::string(command.substr(9))); // the activity model / modal: dump, open, close, pill, act:<n>:<allow|deny|stop|read|open>, select:<n>, key:<a|d|s|r|space|tab|enter>, filter:<t>
			else if (command.starts_with("team:")) team_->test(std::string(command.substr(5))); // team:open, team:new, team:edit:<id>, team:engine:<id>, team:model:<v>, team:modelpopup, team:card:<id>, team:persona:<v>, team:profile, team:dump
			else if (command.starts_with("amsg:")) agentmsg_->test(std::string(command.substr(5))); // amsg:demo, amsg:queue[:teammate], amsg:act:<id>:<action>, amsg:dump
			else if (command.starts_with("flow:")) flows_->test(std::string(command.substr(5))); // flow:demo (the Flow tab with a 5-node flow), flow:demo-bubble, flow:select:<id>, flow:dump
			else if (command.starts_with("board:")) board_->test(std::string(command.substr(6))); // the Agents Board: view:timeline, range:all, select:n, tab:files, csv:path, dump
			else if (command.starts_with("inbox:")) inbox_->test_action({}, std::string(command.substr(6))); // the selected inbox item's action
			else if (command.starts_with("inboxitem:")) { // inboxitem:kind|title|body (tests, screenshots)
				const std::string spec(command.substr(10));
				const size_t a = spec.find('|'), b = a == std::string::npos ? a : spec.find('|', a + 1);
				inbox::Item item;
				item.kind = spec.substr(0, a);
				item.title = a == std::string::npos ? spec : spec.substr(a + 1, b == std::string::npos ? std::string::npos : b - a - 1);
				if (b != std::string::npos) item.body = spec.substr(b + 1);
				for (char& c : item.body) if (c == '~') c = '\n';
				item.id = "test-" + std::to_string(std::hash<std::string>{}(spec));
				item.who = "Maestro";
				item.emoji = "\xF0\x9F\xA6\x89";
				item.dir = fs::current_path().string();
				item.time = static_cast<int64_t>(std::time(nullptr)) - 300;
				inbox_->add(std::move(item), false);
			}
			else if (command == "rule:save" || command == "rule:cancel") session::Approvals::test_close(command == "rule:save"); // the rule editor's buttons
			else if (command.starts_with("ci:")) ci_->open(std::string(command.substr(3))); // Pipelines & MRs: pipelines, mrs, mine, review
			else if (command.starts_with("cisel:")) ci_->test_select(std::atoi(std::string(command.substr(6)).c_str()));
			else if (command.starts_with("branch:")) branch_sheet_->test(std::string(command.substr(7))); // New Worktree on a Branch
			else if (command.starts_with("ciact:")) ci_->test_action(std::string(command.substr(6)));
			else if (command.starts_with("ciwatch:")) ci_->watch_command(std::string(command.substr(8)), fs::current_path().string(), "Fixo", "\xF0\x9F\xA6\x8A", R_INVALID_ID, {}, sessions_->front_session()); // the front session's push (tests)
			else if (command.starts_with("hub:")) { // the Claude hub at a tab: connectors, skills, memory, packs; hub:skill drafts from the last turn
				const std::string t(command.substr(4));
				if (t == "skill") hub_->save_turn_as_skill();
				else hub_->open(t == "skills" ? Hub::Tab::Skills : t == "memory" ? Hub::Tab::Memory : t == "packs" ? Hub::Tab::Packs : t == "kiro" ? Hub::Tab::Kiro : t == "team" ? Hub::Tab::Team : Hub::Tab::Connectors);
			}
			else if (command.starts_with("account:")) account_->test(std::string(command.substr(8))); // account:password:<email>:<password>, account:dump
			else if (command.starts_with("botstart:")) { // botstart:<bot>:<prompt>: a new session of that bot in the shown folder, the prompt sent (tests: two bots at once)
				const std::string args(command.substr(9));
				const size_t colon = args.find(':');
				const std::string key = colon == std::string::npos ? std::string() : sessions_->new_session(workspace_->current_root(), args.substr(0, colon));
				session::AgentView* v = key.empty() ? nullptr : sessions_->session_view(key);
				const bool sent = v && v->deliver(args.substr(colon + 1));
				std::fprintf(stderr, "[test] botstart: %s %s\n", key.empty() ? "-" : key.c_str(), sent ? "sent" : "not sent");
			}
			else if (command.starts_with("autoconflict:")) ConflictResolver::of(*this).test(std::string(command.substr(13))); // automatic merges: dump, undo:<path>, scan
			else if (command.starts_with("conflict:")) ConflictSheet::of(*this).test(std::string(command.substr(9))); // Compare Writers: open:<path>, dump, take:<n>:<a|b|both>, edit:<n>:<text>, apply, ask:<a|b>
			else if (command.starts_with("review:")) workspace_changes_->review().test(std::string(command.substr(7))); // the workspace's review: open, dump, file:<n>, next, viewed, select:<a>:<b>, comment:<text>, send, revert-hunk[:<n>], revert-file, undo, filter:<t>, who:<w>
			else if (command.starts_with("pluginai:")) plugins::AiCenter::of(*this).test(std::string(command.substr(9))); // AI plugins: load:<dir>, load-denied:<dir>, unload:<id>, dump
			else if (command.starts_with("graph:")) graph::GraphService::of(*this).test(std::string(command.substr(6))); // the code graphs: dump, rebuild
			else if (command.starts_with("claims:")) claims_->test(std::string(command.substr(7))); // the live file claims: dump, claim:<session>:<path>, release:<session>
			else if (command.starts_with("changes:")) workspace_changes_->test(std::string(command.substr(8))); // the workspace's changes: dump, show, diff:<n>, forget:<path>, claim:<path>, expand
			else if (command.starts_with("workspaces:")) workspaces_->test(std::string(command.substr(11))); // WORKSPACES: dump, rename:<name>, click:<n>, menu:<n>, new:<folder>, open:<folder>, add:<folder>, close:<n>
			else if (command.starts_with("wsstart:")) workspace_start_->test(std::string(command.substr(8))); // the Workspaces sheet: show, dump, open, new, filter:<text>, select:<n>
			else if (command.starts_with("wsboard:")) workspace_board_->test(std::string(command.substr(8))); // the Workspace board: open, dump, move:<n>:<todo|in-progress|in-review|done|pinned|unpin|auto>, filter:<t>, older, open:<n>, bot:<n>:<k>, fold:<n>, menu:<n>, close
			else if (command.starts_with("wsmanage:")) workspace_manager_->test(std::string(command.substr(9))); // the Workspaces table: open, dump, select:<n>, sort:<k>, filter:<t>, check:<n>, zoom:<n>|out, more, refresh, enter, reveal, close-selected
			else if (command.starts_with("scope:")) { // the search scope (tests): scope:only:a+b, scope:exclude:a+b, scope:reset, scope:dump, scope:deny:<tool>:<path>
				const std::string arg(command.substr(6));
				auto list = [](std::string_view text) {
					std::vector<std::string> out;
					while (!text.empty()) {
						const size_t plus = text.find('+');
						if (std::string item(text.substr(0, plus)); !item.empty()) out.push_back(std::move(item));
						text = plus == std::string_view::npos ? std::string_view() : text.substr(plus + 1);
					}
					return out;
				};
				scope::SearchScope next = workspace_->search_scope();
				if (arg.starts_with("only:")) {
					next.only(list(std::string_view(arg).substr(5)));
					workspace_->set_search_scope(next);
				} else if (arg.starts_with("exclude:")) {
					next.exclude(list(std::string_view(arg).substr(8)));
					workspace_->set_search_scope(next);
				} else if (arg == "reset") {
					next.reset();
					workspace_->set_search_scope(next);
				} else if (arg.starts_with("deny:")) {
					const std::string rest = arg.substr(5);
					const size_t colon = rest.find(':');
					const std::string key = sessions_->front_session();
					const std::string tool = rest.substr(0, colon), path = colon == std::string::npos ? std::string() : rest.substr(colon + 1);
					const char* field = tool == "Grep" || tool == "Glob" || tool == "LS" ? "path" : "file_path";
					session::AgentView* v = sessions_->session_view(key);
					const auto why = sessions_->scope_denial(key, tool, Json::object({ { field, path } }), v ? v->session().cwd() : workspace_->current_root());
					std::fprintf(stderr, "scope:deny %s %s -> %s\n", tool.c_str(), path.c_str(), why ? why->c_str() : "allowed");
				} else if (arg == "dump") {
					const std::string key = sessions_->front_session();
					session::AgentView* v = sessions_->session_view(key);
					std::fprintf(stderr, "scope:dump rules=%s", workspace_->search_scope().to_json().c_str());
					if (v) {
						std::fprintf(stderr, "scope:dump cwd=%s\n", files::generic(v->session().cwd()).c_str());
						for (const std::string& d : v->session().add_dirs()) std::fprintf(stderr, "scope:dump add_dir=%s\n", d.c_str());
						std::fprintf(stderr, "scope:dump map<<\n%s>>\n", sessions_->workspace_map_of(key).c_str());
					}
				}
			}
			else if (command.starts_with("engine:")) sessions_->new_session(workspace_->current_root(), "maestro", std::string(command.substr(7))); // a session on that engine (tests)
			else if (command.starts_with("newws:")) sessions_->test_new_workspace(std::string(command.substr(6))); // the New Workspace sheet: open, engine:<id>, folder:<path>, dump
			else if (command.starts_with("engine-switch:")) engine_switcher_->test(std::string(command.substr(14))); // open, use:<id>, dump
			else if (command.starts_with("usage:")) usage_->test(std::string(command.substr(6))); // AI: Token Usage: open, demo, range:<r>, scope:<s>, engine:<id>, feedback-demo, dump
			else if (command.starts_with("engines:")) engines_->test(std::string(command.substr(8))); // engines:open[:id], tab:<id>, add:<name>=<cmd>, remove:<name>, mode:<m>, dump
			else if (command.starts_with("hubsel:")) hub_->test_select(std::atoi(std::string(command.substr(7)).c_str()));
			else if (command.starts_with("hubact:")) hub_->test_action(std::string(command.substr(7)));
			else if (command == "hubdump") std::fprintf(stderr, "%s", hub_->test_dump().c_str());
			else if (command.starts_with("hubimport:")) hub_->test_import(std::string(command.substr(10)));
			else if (command.starts_with("hubexport:")) hub_->test_export(std::string(command.substr(10)));
			else if (command.starts_with("mcplive:")) { // mcplive:name=status=tools;… as a session's init line says it (tests)
				Json servers = Json::array(), tools = Json::array();
				std::string_view rest = command.substr(8);
				while (!rest.empty()) {
					const size_t semi = rest.find(';');
					const std::string item(rest.substr(0, semi));
					rest = semi == std::string_view::npos ? std::string_view() : rest.substr(semi + 1);
					const size_t a = item.find('='), b = a == std::string::npos ? a : item.find('=', a + 1);
					if (b == std::string::npos) continue;
					const std::string name = item.substr(0, a);
					servers.push(Json::object({ { "name", name }, { "status", item.substr(a + 1, b - a - 1) } }));
					for (int i = std::atoi(item.c_str() + b + 1); i > 0; --i) tools.push(Json(std::format("mcp__{}__t{}", hub::mcp_tool_prefix(name), i)));
				}
				hub::note_mcp_init(Json::object({ { "type", "system" }, { "subtype", "init" }, { "mcp_servers", std::move(servers) }, { "tools", std::move(tools) } }));
			}
			else if (command.starts_with("preview:")) hub_->preview(std::string(command.substr(8)));
			else if (command.starts_with("containers:")) containers_->open(std::string(command.substr(11))); // the Containers modal at a container / project
			else if (command.starts_with("conterr:")) containers_->open_error(static_cast<size_t>(std::atoi(std::string(command.substr(8)).c_str())));
			else if (command.starts_with("surface:")) containers_->surface(std::string(command.substr(8)), fs::current_path().string(), "Fixo", "\xF0\x9F\xA6\x8A", R_INVALID_ID); // a session's docker command (tests)
			else if (command.starts_with("runerr:")) run_->open_error(static_cast<size_t>(std::atoi(std::string(command.substr(7)).c_str())));
			else if (command.starts_with("run:") || command.starts_with("runsel:")) {
				// run:<target> starts a Run target and shows its log; runsel:<target> only shows it
				const bool go = command.starts_with("run:");
				std::string error;
				if (const run::Target* t = run_->resolve(std::string(command.substr(go ? 4 : 7)), error)) {
					if (go) run_->start(*t);
					run_->open(t->id);
				} else {
					std::fprintf(stderr, "%s\n", error.c_str());
				}
			}
			else if (command == "right") { // a right click where the pointer is
				Rwindow_inject_mouse_button(window_, R_MOUSE_RIGHT, R_TRUE);
				Rwindow_inject_mouse_button(window_, R_MOUSE_RIGHT, R_FALSE);
			}
			else if (command == "hold:Mod" || command == "release:Mod") { // a modifier held across clicks (Mod+click)
#ifdef __APPLE__
				Rwindow_inject_key(window_, R_KEY_LEFT_SUPER, command == "hold:Mod", command == "hold:Mod" ? R_MOD_SUPER : 0);
#else
				Rwindow_inject_key(window_, R_KEY_LEFT_CTRL, command == "hold:Mod", command == "hold:Mod" ? R_MOD_CTRL : 0);
#endif
			}
			else if (command.starts_with("key:")) { // key:Enter, key:Shift+Enter (the names of the keymap)
				RKey key;
				Ruint modifiers;
				if (CommandRegistry::parse(command.substr(4), key, modifiers)) {
					Rwindow_inject_key(window_, key, R_TRUE, modifiers);
					Rwindow_inject_key(window_, key, R_FALSE, modifiers);
				}
			}
			else {
				profile::NamedScope command_time("command ", std::string(command).c_str());
				commands_.run(command);
			}
		}
		if (wheel_frames_ > 0) {
			Rwindow_inject_mouse_wheel(window_, 0.0f, wheel_);
			--wheel_frames_;
		}
		Rwindow_request_redraw(window_);
		Rwait_frame(0.01);
		if (profile::enabled()) {
			RFrameStats frame{};
			Rwindow_get_frame_stats(window_, &frame);
			if (frame.frame_index != last_frame_index_) frame_samples_.push_back(frame.layout_ms + frame.paint_ms);
			last_frame_index_ = frame.frame_index;
		}
	}
	if (profile::enabled() && !frame_samples_.empty()) {
		std::vector<double> sorted = frame_samples_;
		std::sort(sorted.begin(), sorted.end());
		double sum = 0.0;
		for (double ms : sorted) sum += ms;
		std::fprintf(stderr, "[profile] frames %zu: layout+paint avg %.2f ms, p95 %.2f ms, max %.2f ms\n", sorted.size(),
			sum / sorted.size(), sorted[sorted.size() * 95 / 100], sorted.back());
	}
	if (const char* capture = std::getenv("EDITOR_CAPTURE")) save_capture(capture);
	RFrameStats stats{};
	Rwindow_get_frame_stats(window_, &stats);
	std::printf("last frame: %u widgets, %u draw calls, paint %.2f ms, render %.2f ms\n", stats.widget_count, stats.draw_call_count,
		stats.paint_ms, stats.render_ms);
	return 0;
}

int EditorApp::run(int argc, char** argv) {
	find_paths();
	// the settings file exists from the first run (beside the .exe on Windows)
	const bool first_run = Config::write_default(config_);
	config_.load_file(Config::user_file());
	config_.inherit_bypass(); // not set in Odin: the user's own Claude Code default mode
	// the macOS-style themes are the new default: the dark theme the old default file wrote follows the system now
	if (config_.appearance_version < 2 && config_.theme == "ObsidianGlass") config_.theme = "System";
	// the AI engines (Claude Code) and the one new sessions run on ([ai] engine)
	engine::register_builtin();
	// Codex, Gemini CLI, OpenCode, Kiro and the agents of [ai.engines.*] (the Agent Client Protocol)
	engine::register_engines(engine::resolve_profiles(config_.engine_overrides()));
	engine::Registry::get().set_default(config_.ai_engine);
	power::set_enabled(config_.ai_keep_awake); // [ai] keep_awake
	// Codex's and Gemini CLI's hooks run Odin's output condenser while [ai] condense is on (condense/engines.hpp)
	condense::sync_engine_hooks(files::home(), panels::condense_hook_command(files::executable_path()), config_.ai_condense);

	profile::mark("config loaded");
	environment::prepare(); // PATH of the login shell, the Vulkan library on macOS
	profile::mark("environment ready");

	RInitDesc desc{};
	desc.backend = R_BACKEND_VULKAN;
	desc.app_name = "Odin";
	Rerror_set_callback(on_raven_error);
	if (!Rinit_ex(&desc)) {
		environment::fatal("Odin cannot start: no Vulkan driver was found.\n\n"
#ifdef _WIN32
			"Install or update the graphics driver (NVIDIA, AMD or Intel): Vulkan comes with it."
#elif defined(__APPLE__)
			"Install MoltenVK (brew install molten-vk) or use the .app, which carries it."
#else
			"Install the Vulkan loader and driver of your GPU (e.g. libvulkan1 mesa-vulkan-drivers)."
#endif
		);
		return 1;
	}
	profile::mark("Raven ready");
	{
		// the GPU, for the crash reports
		char gpu[300] = "";
		Rvulkan_get_device_name(gpu, sizeof(gpu));
		crash::set_gpu(gpu);
	}
	// stuck for 10 s (a call that blocks the UI thread): its stack goes to a hang report, and to
	// Sentry when the user agreed to send crash reports
	hang_beat_.start(2.0, true, [] { crash::ui_beat(); });
	crash::watch_ui(10.0, [](const fs::path& report) { crash_upload::send_hang(report); });
	// the layouts are ours (embedded): no reading of every folder of PATH, the current one and ui/'s
	// subfolders for *.xml / *.csv to auto-declare (Windows: System32 alone has thousands of files)
	Rxml_set_auto_load(R_FALSE);
	if (embedded_ui_) assets::mount(ui_dir_);
	Rfont_set_text_contrast(config_.text_contrast); // before any glyph is drawn
	{
		profile::Scope theme_time("startup.theme+fonts+icons");
		load_theme_and_fonts();
	}

	const std::string layout = files::generic(ui_dir_ / "workspace.xml");
	{
		profile::Scope window_time("startup.window (workspace.xml)");
		window_ = Rwindow_create_from_xml_file(layout.c_str());
	}
	if (window_ == R_INVALID_ID) {
		Rshutdown();
		return 1;
	}
	Rset_backdrop_transparency(config_.ui_transparency);
	// a first run on a 1x screen (Windows at 100%, an ordinary monitor): text drawn at its size
	// in pixels looks small there (a Retina screen doubles it), so the interface starts 15% larger
	if (first_run && Rwindow_get_scale(window_) < 1.25f && config_.ui_scale == 1.0f) {
		config_.ui_scale = static_cast<float>(kLowDpiScale);
		Rset_ui_scale(config_.ui_scale);
		std::string text;
		if (files::read(Config::user_file(), text)) {
			files::write(Config::user_file(), toml_edit::set(std::move(text), "ui", "scale", toml_edit::number(kLowDpiScale)));
		}
	}
	// the icon of the window (Linux taskbars; the Dock outside a .app, patches/raven/0024; Windows takes the .exe's)
	if (std::string png; assets::read(ui_dir_ / "app_icon.png", png)) {
		int w = 0, h = 0;
		if (uint8_t* rgba = Rimage_decode(png.data(), png.size(), &w, &h)) {
			Rwindow_set_icon(window_, rgba, w, h);
			Rpixels_free(rgba);
		}
	}

	layout_ = std::make_unique<Layout>(*this);
	status_bar_ = std::make_unique<StatusBar>(*this);
	keymap_ = std::make_unique<Keymap>(*this);
	docs_ = std::make_unique<DocumentManager>(*this);
	workspace_ = std::make_unique<Workspace>(*this);
	team_ = std::make_unique<Team>(*this); // before the explorer: its TEAM section
	explorer_ = std::make_unique<Explorer>(*this);
	workspace_changes_ = std::make_unique<WorkspaceChanges>(*this); // the workspaces' change ledgers (before WORKSPACES: it reads them)
	workspaces_ = std::make_unique<WorkspacesPanel>(*this); // WORKSPACES: after the explorer (its section) and the sessions (their counts)
	outline_ = std::make_unique<Outline>(*this);
	find_ = std::make_unique<FindWidget>(*this);
	global_search_ = std::make_unique<GlobalSearch>(*this);
	palette_ = std::make_unique<Palette>(*this);
	git_ = std::make_unique<Git>(*this);
	terminal_ = std::make_unique<TerminalPanel>(*this);
	sessions_ = std::make_unique<Sessions>(*this);
	lsp_ = std::make_unique<LspManager>(*this);
	debugger_ = std::make_unique<Debugger>(*this);
	run_ = std::make_unique<RunCenter>(*this);
	containers_ = std::make_unique<ContainersCenter>(*this);
	ci_ = std::make_unique<CiCenter>(*this);
	account_ = std::make_unique<Account>(*this); // Odin Cloud (optional): before the hub, its Team tab
	account_drawer_ = std::make_unique<AccountDrawer>(*this);
	hub_ = std::make_unique<Hub>(*this);
	inbox_ = std::make_unique<Inbox>(*this);
	board_ = std::make_unique<Board>(*this);
	background_ = std::make_unique<Background>(*this);
	activity_ = std::make_unique<ActivityHub>(*this); // the one activity model (src/activity): before the surfaces that read it
	places_ = std::make_unique<Places>(*this);
	flows_ = std::make_unique<FlowCenter>(*this);
	agentmsg_ = std::make_unique<AgentMessages>(*this);
	routines_ = std::make_unique<RoutineCenter>(*this);
	session_ = std::make_unique<Session>(*this);
	panels_ = std::make_unique<ExternalPanels>(*this);
	toast_ = std::make_unique<Toast>(*this);
	remote_ = std::make_unique<RemoteUi>(*this);
	bridge_ = std::make_unique<EditorBridge>(*this);
	browser_ = std::make_unique<browser::Browser>(*this);
	// the bridge first: the sessions restored at startup start Claude with its endpoint
	modules_ = { bridge_.get(), layout_.get(), status_bar_.get(), keymap_.get(), docs_.get(), workspace_.get(), explorer_.get(),
		outline_.get(), find_.get(), global_search_.get(), palette_.get(), git_.get(), terminal_.get(), sessions_.get(), activity_.get(), places_.get(),
		lsp_.get(), debugger_.get(), run_.get(), containers_.get(), ci_.get(), account_.get(), account_drawer_.get(), hub_.get(), inbox_.get(), board_.get(), routines_.get(), background_.get(), session_.get(), panels_.get(), remote_.get() };

	modules_.push_back(browser_.get());
	modules_.push_back(flows_.get());
	engines_ = std::make_unique<EnginesWindow>(*this); // "AI: Engines…" (its models from the flows' cache)
	modules_.push_back(engines_.get());
	engine_switcher_ = std::make_unique<EngineSwitcher>(*this); // "AI: Default Engine…" (Mod+Alt+E, the status bar's engine)
	modules_.push_back(engine_switcher_.get());
	usage_ = std::make_unique<UsageWindow>(*this); // "AI: Token Usage…" (src/analytics)
	modules_.push_back(usage_.get());
	modules_.push_back(agentmsg_.get()); // after flows: it starts queued tasks through them
	crash_sheet_ = std::make_unique<CrashSheet>(*this); // the last crash's sheet, Help: Report a Problem…
	modules_.push_back(crash_sheet_.get());
	clone_sheet_ = std::make_unique<CloneSheet>(*this); // Clone a Repository… (a workspace from a git URL)
	modules_.push_back(clone_sheet_.get());
	branch_sheet_ = std::make_unique<BranchSheet>(*this); // New Worktree on a Branch…
	modules_.push_back(branch_sheet_.get());
	theme_gallery_ = std::make_unique<ThemeGallery>(*this); // Browse VS Code Themes… / Import Theme File… (Open VSX)
	modules_.push_back(theme_gallery_.get());
	plugin_browse_ = std::make_unique<PluginBrowse>(*this); // Plugins › Browse: the marketplace on the GitHub index (P5)
	modules_.push_back(plugin_browse_.get());
	assistant_ = std::make_unique<Assistant>(*this); // the Odin Assistant (the sparkle beside Settings)
	modules_.push_back(assistant_.get());
	modules_.push_back(workspace_changes_.get());
	claims_ = std::make_unique<ClaimsCenter>(*this); // the live file claims (before the sessions' first edits: init sets the gate)
	modules_.push_back(claims_.get());
	modules_.push_back(workspaces_.get());
	workspace_start_ = std::make_unique<WorkspaceStart>(*this); // the Workspaces sheet: after WORKSPACES (its list)
	modules_.push_back(workspace_start_.get());
	workspace_manager_ = std::make_unique<WorkspaceManager>(*this); // the Workspaces table: after WORKSPACES (its list) and Sessions
	modules_.push_back(workspace_manager_.get());
	workspace_board_ = std::make_unique<WorkspaceBoard>(*this); // the Workspace board (kanban): after WORKSPACES and the activity hub
	modules_.push_back(workspace_board_.get());
	plans_ = std::make_unique<plan::PlanCenter>(*this); // Plan Review (src/plan): after the sessions
	modules_.push_back(plans_.get());
	plugins_ = std::make_unique<PluginManager>(*this); // plugins (src/plugins): last, its contributions go to the modules above
	modules_.push_back(plugins_.get());
	contrib_ui_ = std::make_unique<ContribUi>(*this); // contributed status / title / sidebar items: last (the sidebar is there)
	modules_.push_back(contrib_ui_.get());
	register_commands();
	// every command run, in the crash reports' breadcrumbs (its id only)
	CommandRegistry::set_observer([](std::string_view id) { log::breadcrumb("command", id); });
	for (Module* module : modules_) {
		profile::NamedScope init_time("startup.init ", typeid(*module).name());
		module->init();
	}
	team_->open_panel(); // the sidebar's TEAM & BOTS: its sections are there now
	ConflictResolver::of(*this).init(); // two bots on one file: merged by Odin ([agents] conflicts)
	graph::GraphService::of(*this).init(); // each workspace's code graph, in the background (src/graph)
	profile::mark("modules ready");
	reload_keybindings(true);
	commands_.register_shortcuts(window_);
	commands_.on_changed([this] { refresh_shortcut_hints(); });
	menu_bar_ = std::make_unique<MenuBar>(*this); // every command is there now
	menu_bar_->init();
	// keybindings.json edited by hand (or by another editor window): applied when saved
	keybindings_watcher_ = std::make_unique<FileWatcher>();
	keybindings_watcher_->start(keybindings::file(), [this] {
		post_ui([this] { reload_keybindings(true); });
	});

	Rwindow_set_close_callback(window_, &EditorApp::on_close, this);
	Rwindow_set_drop_callback(window_, &EditorApp::on_drop, this);
	Rset_frame_callback(&EditorApp::on_frame, this);
	Rwindow_set_event_hook(window_, &EditorApp::on_window_event, this);

	// arguments: a folder becomes the workspace, files open as tabs (project mode); nothing: the
	// Workspaces sheet (the last active one selected: Enter reopens it); no workspace yet: the New
	// Workspace sheet (a folder and a first AI session; the last project is kept for "Back to Project")
	std::error_code error;
	const std::vector<std::string> args(argv + 1, argv + argc);
	if (session::start_mode(args) == session::StartMode::Project) {
		for (const std::string& arg : args) {
			if (arg.empty() || arg[0] == '-') continue;
			if (remote::is_uri(arg)) remote_->open_folder(arg); // odin-editor ssh://host/path
			else if (fs::is_directory(arg, error) || WorkspaceFile::is_workspace_file(arg)) workspace_->open_folder(arg);
			else docs_->open(arg);
		}
	} else {
		session_->restore(false);
		if (!workspace_start_->show()) sessions_->show_start_screen();
	}
	// `--target=<key>` (New Window with Target…): this window connects there and asks for a folder
	for (const std::string& arg : args)
		if (arg.starts_with("--target="))
			if (const auto t = remote::Target::parse(arg.substr(9)); t && !t->local()) remote_->connect(*t, [this] { remote_->show_folder_picker(); });
	layout_->apply_responsive();
	refresh_chrome();
	refresh_shortcut_hints();
	profile::mark("before first frame");
	crash_sheet_->after_start(); // "Odin closed unexpectedly last time" when it did

	int code = 0;
	if (const char* frames = std::getenv("EDITOR_FRAMES")) {
		code = run_automated(std::atoi(frames));
	} else {
		// sleeps until something happens: no frame is drawn for nothing
		while (Rwait_frame(-1.0)) {
		}
	}
	// the window closed without Exit (the system ended the loop): the session as it is. Exit / the
	// close button saved it already, before their close_all: saved again now, every workspace's
	// tabs would be written empty (they were lost on the next launch)
	// (EDITOR_FINAL_SAVE=1: an automated run ends as a real one does, for the tests of this)
	if (!std::exchange(quit_saved_, false) && (!std::getenv("EDITOR_FRAMES") || std::getenv("EDITOR_FINAL_SAVE"))) session_->save();

	// the session is saved: a shutdown that hangs (a thread on a pipe, a child that never answers) no
	// longer keeps a closed editor alive holding its locks (Windows: "already running" on the next launch)
	Process::exit_watchdog(10);
	crash::stop_watch_ui();
	hang_beat_.cancel();
	keybindings_watcher_.reset(); // its thread stops before what it posts to goes
	plugins::HostClient::of(*this).shutdown(); // the plugin host stops first
	graph::GraphService::of(*this).shutdown(); // the graphs being built deliver nothing after this
	for (auto it = modules_.rbegin(); it != modules_.rend(); ++it) (*it)->shutdown();
	power::shutdown(); // the sleep assertion goes with the app
	Rshutdown();
	return code;
}

} // namespace ed
