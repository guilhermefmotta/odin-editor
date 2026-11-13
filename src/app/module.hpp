// Base of the editor's modules: each one owns a region of the window or a
// service, registers its commands in init() and releases what it holds in
// shutdown(). Modules reach each other through the EditorApp.
#pragma once

namespace ed {

class EditorApp;

class Module {
public:
	explicit Module(EditorApp& app) : app_(app) {}
	virtual ~Module() = default;
	Module(const Module&) = delete;
	Module& operator=(const Module&) = delete;

	// widgets of ui/workspace.xml exist; register commands here
	virtual void init() {}
	// before Rshutdown: stop threads and child processes
	virtual void shutdown() {}

protected:
	EditorApp& app_;
};

} // namespace ed
