// Restores the workspace, open files, cursors, panes and panel layout of the last run.
#pragma once

#include "app/module.hpp"

#include <filesystem>

namespace ed {

namespace fs = std::filesystem;

class Session : public Module {
public:
	using Module::Module;
	// reopen: the last workspace and its tabs; else only the settings (keymap) and the last
	// project, for "Back to Project" (the start screen shows the sessions instead)
	void restore(bool reopen = true);
	void save();

	// the tabs of one workspace (config/workspaces/<hash>.txt): saved when it is
	// left, reopened when it is opened again
	void save_tabs(const fs::path& folder);
	bool restore_tabs(const fs::path& folder);
	bool restoring() const { return restoring_; }

private:
	bool restoring_ = false;
};

} // namespace ed
