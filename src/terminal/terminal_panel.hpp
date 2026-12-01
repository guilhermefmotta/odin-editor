// The embedded terminal (bottom panel): a PTY (forkpty / ConPTY) and libvterm,
// drawn by a Raven Custom widget. One tab per terminal; Ctrl+` toggles the panel.
#pragma once

#include "app/module.hpp"

#include <Raven.h>

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace ed {

namespace remote {
class Host;
}

namespace fs = std::filesystem;

class TerminalView;

class TerminalPanel : public Module {
public:
	using Module::Module;
	~TerminalPanel() override;
	void init() override;
	void shutdown() override;

	void toggle();
	// a terminal tab running `command` (empty: the user's shell) in cwd with extra
	// "NAME=value" variables; returns the tab content, R_INVALID_ID on failure
	Rid open(const std::string& title, const std::vector<std::string>& command, const fs::path& cwd,
		const std::vector<std::string>& env = {});
	bool alive(Rid terminal) const;
	// a terminal a remote host kept (a persistent server's session): a tab attached to it, its
	// scrollback replayed first
	Rid attach(const std::shared_ptr<remote::Host>& host, const std::string& session, const std::string& title);
	// terminals open on a remote target (the Ports sheet scans while > 0)
	size_t remote_open() const;
	// types text into a terminal as a paste (bracketed when the program asked), shows and focuses it
	bool paste(Rid terminal, std::string_view text);
	bool exists(Rid terminal) const;
	void show(Rid terminal);
	// closes the tab (the process is hung up)
	void close(Rid terminal);
	// whether the bottom panel shows this terminal now
	bool showing(Rid terminal) const;
	// a program runs in it (other than the shell)
	bool busy(Rid terminal) const;

private:
	TerminalView* find(Rid terminal) const;
	void update_title(TerminalView& view);
	fs::path default_cwd() const;
	bool confirm_close(Rid terminal);

	struct Entry {
		std::shared_ptr<TerminalView> view;
		std::string title;
		bool remote = false;
		bool shell = true; // the user's shell (not a program started in the tab)
	};
	std::vector<Entry> views_;
};

} // namespace ed
