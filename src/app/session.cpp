// session.txt in the config folder, one "key=value" per line:
//   folder=/path/to/workspace
//   keymap=vim
//   file=0|12|4|/path/to/file.c      (pane | line | column | path)
//   active=/path/to/file.c
#include "app/session.hpp"

#include "app/editor_app.hpp"
#include "core/files.hpp"
#include "editor/document_manager.hpp"
#include "editor/keymap.hpp"
#include "workspace/workspace.hpp"

#include <format>
#include <sstream>

namespace ed {

namespace {
fs::path session_file() { return files::config_dir() / "session.txt"; }
}

void Session::save() {
	std::string out;
	Workspace& ws = app_.workspace();
	if (ws.has_folder()) out += "folder=" + files::generic(ws.folder()) + "\n";
	const KeymapMode mode = app_.keymap().mode();
	out += std::format("keymap={}\n", mode == KeymapMode::Vim ? "vim" : mode == KeymapMode::Emacs ? "emacs" : "default");
	for (const auto& doc : app_.docs().all()) {
		if (doc->untitled()) continue;
		const TextPos pos = doc->cursor();
		out += std::format("file={}|{}|{}|{}\n", doc->pane(), pos.line, pos.column, files::generic(doc->path()));
	}
	if (Document* doc = app_.docs().current(); doc && !doc->untitled()) out += "active=" + files::generic(doc->path()) + "\n";
	files::write(session_file(), out);
}

void Session::restore() {
	std::string text;
	if (!files::read(session_file(), text)) return;
	std::istringstream in(text);
	std::string line, active;
	std::error_code error;
	while (std::getline(in, line)) {
		const size_t eq = line.find('=');
		if (eq == std::string::npos) continue;
		const std::string key = line.substr(0, eq), value = line.substr(eq + 1);
		if (key == "folder" && fs::is_directory(value, error)) app_.workspace().open_folder(value);
		else if (key == "keymap") app_.keymap().set_mode(value == "vim" ? KeymapMode::Vim : value == "emacs" ? KeymapMode::Emacs : KeymapMode::Default);
		else if (key == "file") {
			int pane = 0, l = 0, c = 0;
			char path[4096] = {};
			if (std::sscanf(value.c_str(), "%d|%d|%d|%4095[^\n]", &pane, &l, &c, path) == 4 && fs::exists(path, error)) {
				// the second pane is not restored yet: everything opens in the first
				if (Document* doc = app_.docs().open(path)) {
					doc->set_cursor({ l, c });
					doc->scroll_to_line(l);
				}
			}
		} else if (key == "active") active = value;
	}
	if (!active.empty() && fs::exists(active, error)) app_.docs().open(active);
}

} // namespace ed
