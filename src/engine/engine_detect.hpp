// What of each engine is on this machine (installed, where, its version, logged in), found once
// in the background and kept: the UI reads `get` every frame and never starts a process for it.
// `refresh` looks again (Settings › AI opens it, the new-session sheet the first time).
#pragma once

#include "engine/engine_catalog.hpp"

#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace ed::engine {

class Detector {
public:
	static Detector& get();

	// what is known of an engine (State::Unknown: not looked at yet)
	Detection of(const std::string& id) const;
	std::map<std::string, Detection> all() const;
	// looks at every profile on a worker thread (`which`, `--version`, the credential files);
	// `done` runs on the UI thread after. One look at a time: a refresh during one runs after it.
	void refresh(const std::vector<EngineProfile>& profiles, std::function<void()> done = {});
	// refresh() unless it already ran (or runs)
	void ensure(const std::vector<EngineProfile>& profiles, std::function<void()> done = {});

private:
	mutable std::mutex mutex_;
	std::map<std::string, Detection> found_;
	bool started_ = false, running_ = false, again_ = false;
	std::vector<EngineProfile> again_profiles_;
	std::vector<std::function<void()>> waiting_;
};

} // namespace ed::engine
