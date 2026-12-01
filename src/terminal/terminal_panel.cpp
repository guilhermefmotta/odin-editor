#include "terminal/terminal_panel.hpp"

#include "app/editor_app.hpp"
#include "app/layout.hpp"
#include "core/files.hpp"
#include "core/ui_kit.hpp"
#include "core/raven.hpp"
#include "terminal/terminal_view.hpp"
#include "workspace/workspace.hpp"
#include "remote/host.hpp"
#include "remote/remote_pty.hpp"
#include "remote/ports_ui.hpp"
#include "remote/remote_ui.hpp"

#include <algorithm>
#include <format>

namespace ed {

TerminalPanel::~TerminalPanel() = default;

void TerminalPanel::init() {
	auto& c = app_.commands();
	c.add("terminal.toggle", "Toggle Terminal", "Ctrl+`", [this] { toggle(); });
	c.add("terminal.new", "New Terminal", "Ctrl+Shift+`", [this] { open("", {}, default_cwd()); });
	c.add("terminal.copy", "Terminal: Copy Selection", "", [this] {
		const int index = Rtab_view_get_active(app_.layout().bottom_tabs());
		if (TerminalView* view = find(Rtab_view_get_tab(app_.layout().bottom_tabs(), index))) view->copy_selection();
	});
	c.add("terminal.paste", "Terminal: Paste", "", [this] {
		const int index = Rtab_view_get_active(app_.layout().bottom_tabs());
		if (TerminalView* view = find(Rtab_view_get_tab(app_.layout().bottom_tabs(), index))) view->paste_clipboard();
	});
}

void TerminalPanel::shutdown() {
	// joins the I/O threads and hangs the children up
	views_.clear();
}

fs::path TerminalPanel::default_cwd() const {
	const Workspace& ws = app_.workspace();
	return ws.has_folder() ? ws.current_root() : files::home(); // the project of the current file
}

TerminalView* TerminalPanel::find(Rid terminal) const {
	for (const auto& e : views_) {
		if (e.view->widget() == terminal) return e.view.get();
	}
	return nullptr;
}

bool TerminalPanel::exists(Rid terminal) const { return terminal != R_INVALID_ID && find(terminal) != nullptr; }

size_t TerminalPanel::remote_open() const {
	size_t n = 0;
	for (const Entry& e : views_) n += e.remote && e.view && e.view->widget() != R_INVALID_ID ? 1 : 0;
	return n;
}

bool TerminalPanel::alive(Rid terminal) const {
	const TerminalView* view = find(terminal);
	return view && view->alive();
}

void TerminalPanel::toggle() {
	Layout& layout = app_.layout();
	if (layout.bottom_visible()) {
		layout.show_bottom(false);
		return;
	}
	if (views_.empty()) {
		open("", {}, default_cwd());
		return;
	}
	layout.show_bottom(true);
	const int index = Rtab_view_get_active(layout.bottom_tabs());
	if (index >= 0) Rwidget_focus(Rtab_view_get_tab(layout.bottom_tabs(), index));
}

Rid TerminalPanel::open(const std::string& title, const std::vector<std::string>& command, const fs::path& cwd,
	const std::vector<std::string>& env) {
	auto view = std::make_shared<TerminalView>(app_.code_font(), std::max(11.0f, app_.config().font_size - 1.0f));
	std::string name = title;
	if (remote::is_remote_path(cwd)) {
		// a folder of a remote target: the shell runs there, through its server's pty (docs/remote.md)
		const remote::Located at = remote::host_for(cwd);
		if (!at.host || !at.host->connected()) {
			app_.status("Cannot open a terminal on {}: not connected", remote::key_of(files::generic(cwd)));
			return R_INVALID_ID;
		}
		auto host = at.host;
		const std::string path = at.path;
		const bool ok = view->start_with([host, path, command, env](int rows, int cols) {
			remote::SpawnSpec spec;
			spec.argv = command;
			spec.cwd = path;
			spec.env = env;
			spec.env.push_back("TERM_PROGRAM=custom_editor");
			spec.rows = rows;
			spec.cols = cols;
			spec.persist = true; // kept on the host across a dropped connection (a persistent server)
			return remote::spawn_pty(host, std::move(spec));
		});
		if (!ok) {
			app_.status("Cannot start a shell on {}", host->target().label());
			return R_INVALID_ID;
		}
		if (name.empty()) name = command.empty() ? host->target().label().substr(host->target().label().find(' ') + 1) : files::name_of(command.front());
	} else if (!view->start(command, cwd, env)) {
		app_.status("Cannot start {}", command.empty() ? std::string("the shell") : command.front());
		return R_INVALID_ID;
	}
	const Rid widget = view->widget();
	if (name.empty()) name = files::name_of(command.empty() ? Pty::default_shell().front() : command.front());
	views_.push_back({ view, name, remote::is_remote_path(cwd), command.empty() });
	if (remote::is_remote_path(cwd)) app_.remote().ports().poke(); // a shell there may start servers
	view->set_on_change([this, widget] {
		if (TerminalView* v = find(widget)) update_title(*v);
	});
	view->set_on_destroyed([this, widget] {
		std::erase_if(views_, [&](const Entry& e) { return e.view->widget() == widget || e.view->widget() == R_INVALID_ID; });
		app_.layout().bottom().forget(widget);
		app_.layout().bottom().collapse_if_empty(); // the panel folds with its last tab
	});
	const Rid tabs = app_.layout().bottom_tabs();
	app_.layout().bottom().on_close(widget, [this](Rid page) { return confirm_close(page); });
	Rtab_view_add_tab(tabs, name.c_str(), widget);
	app_.layout().show_bottom(true);
	Rtab_view_show_tab(tabs, widget);
	Rwidget_focus(widget);
	return widget;
}

Rid TerminalPanel::attach(const std::shared_ptr<remote::Host>& host, const std::string& session, const std::string& title) {
	if (!host) return R_INVALID_ID;
	auto view = std::make_shared<TerminalView>(app_.code_font(), std::max(11.0f, app_.config().font_size - 1.0f));
	if (!view->start_with([host, session](int rows, int cols) { return remote::attach_pty(host, session, rows, cols); })) return R_INVALID_ID;
	const Rid widget = view->widget();
	const std::string name = title + " ⟲";
	views_.push_back({ view, name, true, true });
	view->set_on_change([this, widget] {
		if (TerminalView* v = find(widget)) update_title(*v);
	});
	view->set_on_destroyed([this, widget] {
		std::erase_if(views_, [&](const Entry& e) { return e.view->widget() == widget || e.view->widget() == R_INVALID_ID; });
		app_.layout().bottom().forget(widget);
		app_.layout().bottom().collapse_if_empty(); // the panel folds with its last tab
	});
	const Rid tabs = app_.layout().bottom_tabs();
	app_.layout().bottom().on_close(widget, [this](Rid page) { return confirm_close(page); });
	Rtab_view_add_tab(tabs, name.c_str(), widget);
	app_.layout().show_bottom(true);
	Rtab_view_show_tab(tabs, widget);
	return widget;
}

void TerminalPanel::update_title(TerminalView& view) {
	const auto it = std::find_if(views_.begin(), views_.end(), [&](const Entry& e) { return e.view.get() == &view; });
	if (it == views_.end()) return;
	std::string text = it->title;
	if (!view.title().empty() && it->title.find("claude") == std::string::npos) text = view.title();
	if (!view.alive()) text += "  (exited)";
	Rtab_view_set_tab_title(app_.layout().bottom_tabs(), view.widget(), text.c_str());
}

void TerminalPanel::show(Rid terminal) {
	if (!exists(terminal)) return;
	app_.layout().show_bottom(true);
	Rtab_view_show_tab(app_.layout().bottom_tabs(), terminal);
	Rwidget_focus(terminal);
}

bool TerminalPanel::showing(Rid terminal) const {
	if (!exists(terminal) || !app_.layout().bottom_visible()) return false;
	const Rid tabs = app_.layout().bottom_tabs();
	return Rtab_view_get_tab(tabs, Rtab_view_get_active(tabs)) == terminal;
}

bool TerminalPanel::busy(Rid terminal) const {
	const auto it = std::find_if(views_.begin(), views_.end(), [&](const Entry& e) { return e.view->widget() == terminal; });
	if (it == views_.end() || !it->view->alive()) return false;
	// a shell: busy while a job holds its foreground; a program started in the tab: while it runs
	return !it->shell || it->view->terminal().busy();
}

// the ✕ of a terminal's tab: it ends the terminal, after asking when a program still runs in it
bool TerminalPanel::confirm_close(Rid terminal) {
	if (!busy(terminal)) return true;
	const char* title = Rtab_view_get_tab_title(app_.layout().bottom_tabs(), terminal);
	return confirm(app_.window(), "Close Terminal",
		std::format("A program is still running in \"{}\".\n\nClose the terminal and end it?", title ? title : "the terminal"));
}

void TerminalPanel::close(Rid terminal) {
	if (!exists(terminal)) return;
	// the destroy callback of the view removes it from views_
	Rwidget_destroy(terminal);
}

bool TerminalPanel::paste(Rid terminal, std::string_view text) {
	TerminalView* view = find(terminal);
	if (!view || !view->alive()) return false;
	view->terminal().paste(text);
	show(terminal);
	Rwidget_focus(view->widget());
	return true;
}

} // namespace ed
