// Restores the workspace, open files, cursors, panes and panel layout of the last run.
#pragma once

#include "app/module.hpp"

namespace ed {

class Session : public Module {
public:
	using Module::Module;
	void restore();
	void save();
};

} // namespace ed
