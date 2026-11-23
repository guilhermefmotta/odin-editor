// EDITOR_PROFILE=1: how long the editor's heavy operations take, on stderr
// ("[profile] workspace.scan 812.4 ms"). Off (the default), a scope costs one
// branch on a cached flag.
#pragma once

#include <chrono>
#include <cstdio>
#include <cstdlib>

namespace ed::profile {

inline bool enabled() {
	static const bool on = [] {
		const char* v = std::getenv("EDITOR_PROFILE");
		return v && *v && *v != '0';
	}();
	return on;
}

class Scope {
public:
	explicit Scope(const char* name) : name_(enabled() ? name : nullptr) {
		if (name_) start_ = std::chrono::steady_clock::now();
	}
	~Scope() {
		if (!name_) return;
		const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start_).count();
		std::fprintf(stderr, "[profile] %s %.1f ms\n", name_, ms);
	}
	Scope(const Scope&) = delete;
	Scope& operator=(const Scope&) = delete;

private:
	const char* name_;
	std::chrono::steady_clock::time_point start_;
};

} // namespace ed::profile
