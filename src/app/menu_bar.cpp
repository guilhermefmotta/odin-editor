#include "app/menu_bar.hpp"

#include "app/editor_app.hpp"
#include "core/command_registry.hpp"

#include <cstdio>
#include <vector>

namespace ed {

namespace {

struct Line {
	const char* command; // "" a separator
	const char* title;
};
struct Menu {
	const char* title;
	std::vector<Line> lines;
};

// what a macOS application has, in the order the system's have it; the rest is in the command palette
const std::vector<Menu>& menus() {
	static const std::vector<Menu> kMenus = {
		{ "File", {
			{ "ai.new", "New Session" }, { "workspace.new", "New Workspace\xE2\x80\xA6" }, { "file.new", "New File" }, { "window.new", "New Window" }, { "", "" },
			{ "file.open", "Open\xE2\x80\xA6" }, { "file.open_folder", "Open Folder\xE2\x80\xA6" }, { "remote.recent", "Open Recent\xE2\x80\xA6" }, { "git.clone", "Clone Repository\xE2\x80\xA6" }, { "remote.connect", "Connect to Host\xE2\x80\xA6" }, { "", "" },
			{ "file.save", "Save" }, { "file.save_as", "Save As\xE2\x80\xA6" }, { "file.save_all", "Save All" }, { "", "" },
			{ "file.close", "Close" }, { "", "" },
			{ "settings.open", "Settings\xE2\x80\xA6" } } },
		{ "Edit", {
			{ "edit.undo", "Undo" }, { "edit.redo", "Redo" }, { "ai.undo_turn", "Undo Agent\u2019s Turn" }, { "ai.redo_turn", "Redo Agent\u2019s Turn" }, { "", "" },
			{ "edit.cut", "Cut" }, { "edit.copy", "Copy" }, { "edit.paste", "Paste" }, { "edit.select_all", "Select All" }, { "", "" },
			{ "find.show", "Find\xE2\x80\xA6" }, { "find.show_replace", "Find and Replace\xE2\x80\xA6" }, { "search.show", "Find in Files\xE2\x80\xA6" }, { "", "" },
			{ "lsp.rename", "Rename Symbol\xE2\x80\xA6" }, { "lsp.format", "Format Document" }, { "lsp.code_actions", "Code Actions\xE2\x80\xA6" } } },
		{ "View", {
			{ "palette.commands", "Command Palette\xE2\x80\xA6" }, { "", "" },
			{ "view.sidebar", "Show or Hide Sidebar" }, { "ai.changes", "Show or Hide Inspector" }, { "view.bottom", "Show or Hide Bottom Panel" }, { "terminal.toggle", "Show or Hide Terminal" }, { "", "" },
			{ "files.show", "Files\xE2\x80\xA6" }, { "outline.show", "Outline\xE2\x80\xA6" }, { "ai.sessions_list", "Sessions\xE2\x80\xA6" }, { "lsp.problems", "Problems\xE2\x80\xA6" }, { "", "" },
			{ "pane.split", "Split Editor" }, { "view.wrap", "Word Wrap" }, { "view.zen", "Zen Mode" }, { "view.theme", "Theme\xE2\x80\xA6" }, { "", "" },
			{ "view.zoom_in", "Zoom In" }, { "view.zoom_out", "Zoom Out" }, { "view.zoom_reset", "Actual Size" } } },
		{ "Go", {
			{ "outline.back", "Back" }, { "outline.forward", "Forward" }, { "", "" },
			{ "palette.quick", "File\xE2\x80\xA6" }, { "outline.focus", "Symbol in File\xE2\x80\xA6" }, { "lsp.workspace_symbols", "Symbol in Workspace\xE2\x80\xA6" }, { "goto.show", "Line\xE2\x80\xA6" }, { "", "" },
			{ "outline.goto_definition", "Definition" }, { "outline.references", "References" }, { "", "" },
			{ "ai.resume_any", "Session\xE2\x80\xA6" }, { "workspace.next", "Next Workspace" }, { "workspace.previous", "Previous Workspace" } } },
		{ "Agent", {
			{ "ai.new_here", "New Session Here" }, { "ai.continue_in", "Add Engine to This Session\xE2\x80\xA6" }, { "", "" },
			{ "ai.stop", "Stop" }, { "ai.restart", "Restart Session" }, { "workspace.stop", "Stop Every Bot of This Workspace" }, { "", "" },
			{ "ai.ask_selection", "Ask about Selection\xE2\x80\xA6" }, { "ai.explain", "Explain Selection" }, { "ai.refactor", "Refactor Selection\xE2\x80\xA6" }, { "ai.add_context", "Add Selection to Context" }, { "", "" },
			{ "ai.review", "Review Changes\xE2\x80\xA6" }, { "ai.accept_all", "Accept All Changes" }, { "", "" },
			{ "ai.send_file", "Add Current File to Context" }, { "ai.edit_context", "Edit Context\xE2\x80\xA6" }, { "", "" },
			{ "activity.show", "Activity\xE2\x80\xA6" }, { "inbox.show", "Waiting for You\xE2\x80\xA6" }, { "team.show", "Team & Bots\xE2\x80\xA6" }, { "board.show", "Bots Board\xE2\x80\xA6" }, { "routines.show", "Routines\xE2\x80\xA6" }, { "ai.skills", "Skills\xE2\x80\xA6" }, { "ai.engines", "Engines\xE2\x80\xA6" } } },
		{ "Git", {
			{ "git.studio", "Git Studio\xE2\x80\xA6" }, { "git.worktree_new", "New Worktree\xE2\x80\xA6" }, { "git.checkout", "Switch Branch\xE2\x80\xA6" }, { "", "" },
			{ "git.commit", "Commit" }, { "git.push", "Push" }, { "git.pull", "Pull" }, { "git.fetch", "Fetch" }, { "git.stash", "Stash Changes\xE2\x80\xA6" }, { "", "" },
			{ "ci.show", "Pipelines & Merge Requests\xE2\x80\xA6" }, { "git.new_mr", "New Merge Request\xE2\x80\xA6" } } },
		{ "Run", {
			{ "run.show", "Run Targets\xE2\x80\xA6" }, { "run.start", "Start Last Target" }, { "run.stop", "Stop Last Target" }, { "", "" },
			{ "debug.continue", "Start or Continue Debugging" }, { "debug.stop", "Stop Debugging" }, { "debug.next", "Step Over" }, { "debug.step_in", "Step Into" }, { "debug.step_out", "Step Out" }, { "debug.toggle_breakpoint", "Toggle Breakpoint" }, { "", "" },
			{ "builds.show", "Builds\xE2\x80\xA6" }, { "containers.show", "Containers\xE2\x80\xA6" }, { "terminal.new", "New Terminal" } } },
		{ "Help", {
			{ "assistant.open", "Ask Odin\xE2\x80\xA6" }, { "settings.shortcuts", "Keyboard Shortcuts\xE2\x80\xA6" }, { "", "" },
			{ "help.report_problem", "Report a Problem\xE2\x80\xA6" }, { "help.crash_reports", "Open Crash Reports" } } },
	};
	return kMenus;
}

} // namespace

void MenuBar::init() {
#ifdef __APPLE__
	static const char kXml[] = R"(<MenuBar Name="app.menubar"/>)";
	const Rid host = app_.widget("app.menubar.host");
	if (host == R_INVALID_ID) return;
	bar_ = Rwidget_create_from_xml(kXml, sizeof(kXml) - 1);
	if (bar_ == R_INVALID_ID) return;
	for (const Menu& m : menus()) {
		const Rid menu = Rmenu_add_menu(bar_, m.title);
		bool separator = false, any = false;
		for (const Line& l : m.lines) {
			if (!*l.command) {
				separator = any;
				continue;
			}
			if (!app_.commands().find(l.command)) {
				std::fprintf(stderr, "menu bar: no command \"%s\"\n", l.command);
				continue;
			}
			if (separator) Rmenu_add_separator(menu);
			separator = false;
			any = true;
			Entry& e = entries_.emplace_back(Entry{ this, l.command, l.title, std::string(m.title) + " / " + l.title });
			e.item = Rmenu_add_item(menu, l.title);
			Rmenu_item_set_clicked_callback(e.item, [](Rid, void* user_data) {
				auto* entry = static_cast<Entry*>(user_data);
				post_ui([self = entry->self, id = entry->command] { self->app_.commands().run(id); });
			}, &e);
		}
	}
	Rwidget_add_child(host, bar_);
	show_shortcuts();
	app_.commands().on_changed([this] { show_shortcuts(); });
#endif
}

void MenuBar::show_shortcuts() {
	for (const Entry& e : entries_) {
		RKey key = R_KEY_UNKNOWN;
		Ruint modifiers = 0;
		// (the text commands have none of their own: the field with the keyboard runs them)
		static constexpr std::pair<const char*, const char*> kText[] = { { "edit.undo", "Mod+Z" }, { "edit.redo", "Mod+Shift+Z" }, { "edit.cut", "Mod+X" },
			{ "edit.copy", "Mod+C" }, { "edit.paste", "Mod+V" }, { "edit.select_all", "Mod+A" } };
		const Command* c = app_.commands().find(e.command);
		std::string keys = c ? c->keys : std::string();
		for (const auto& [id, k] : kText)
			if (keys.empty() && e.command == id) keys = k;
		if (keys.empty() || !CommandRegistry::parse(keys, key, modifiers)) key = R_KEY_UNKNOWN, modifiers = 0;
		Rmenu_item_set_shortcut(e.item, key, modifiers);
	}
}

std::string MenuBar::dump() const {
	std::string out = bar_ != R_INVALID_ID && Rmenu_bar_is_native(bar_) ? "native\n" : "none\n";
	for (const Entry& e : entries_) out += e.path + "  " + app_.commands().shortcut(e.command) + "\n";
	return out;
}

} // namespace ed
