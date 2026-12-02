#include "engine/engine_detect.hpp"

#include "core/files.hpp"
#include "core/process.hpp"
#include "core/raven.hpp"

#include <cstdlib>

namespace ed::engine {

Detector& Detector::get() {
	static Detector detector;
	return detector;
}

Detection Detector::of(const std::string& id) const {
	std::lock_guard lock(mutex_);
	const auto it = found_.find(id);
	return it == found_.end() ? Detection{} : it->second;
}

std::map<std::string, Detection> Detector::all() const {
	std::lock_guard lock(mutex_);
	return found_;
}

void Detector::ensure(const std::vector<EngineProfile>& profiles, std::function<void()> done) {
	{
		std::lock_guard lock(mutex_);
		if (started_) {
			if (done) {
				if (running_) waiting_.push_back(std::move(done));
				else post_ui(std::move(done));
			}
			return;
		}
	}
	refresh(profiles, std::move(done));
}

void Detector::refresh(const std::vector<EngineProfile>& profiles, std::function<void()> done) {
	{
		std::lock_guard lock(mutex_);
		started_ = true;
		if (done) waiting_.push_back(std::move(done));
		if (running_) {
			again_ = true;
			again_profiles_ = profiles;
			return;
		}
		running_ = true;
		for (const EngineProfile& p : profiles) {
			Detection& d = found_[p.id];
			if (d.state == Detection::State::Unknown) d.state = Detection::State::Checking;
		}
	}
	run_async_slow([this, profiles] {
		DetectEnv env;
		env.which = [](const std::string& program) { return Process::which(program); };
		env.version_text = [](const std::vector<std::string>& argv) {
			const ProcessResult r = Process::run(argv, files::home());
			return r.out.empty() ? r.err : r.out;
		};
		env.has_env = [](const std::string& name) {
			const char* v = std::getenv(name.c_str());
			return v && *v;
		};
		env.home = files::home();
		std::map<std::string, Detection> found;
		for (const EngineProfile& p : profiles) found[p.id] = detect(p, env);
		post_ui([this, found = std::move(found)] {
			std::vector<std::function<void()>> callbacks;
			std::vector<EngineProfile> again;
			{
				std::lock_guard lock(mutex_);
				for (const auto& [id, d] : found) found_[id] = d;
				running_ = false;
				callbacks.swap(waiting_);
				if (again_) {
					again_ = false;
					again.swap(again_profiles_);
				}
			}
			for (auto& cb : callbacks) cb();
			if (!again.empty()) refresh(again);
		});
	});
}

} // namespace ed::engine
