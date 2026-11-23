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

// a moment of the startup: "[profile] @ first frame 182.3 ms" since the process started
inline std::chrono::steady_clock::time_point process_start() {
	static const auto start = std::chrono::steady_clock::now();
	return start;
}

inline void mark(const char* what) {
	if (!enabled()) return;
	const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - process_start()).count();
	std::fprintf(stderr, "[profile] @ %s %.1f ms\n", what, ms);
}

// a scope per module init (the name is built only when profiling)
class NamedScope {
public:
	explicit NamedScope(const char* prefix, const char* name) {
		if (!enabled()) return;
		std::snprintf(buffer_, sizeof(buffer_), "%s%s", prefix, name);
		start_ = std::chrono::steady_clock::now();
		on_ = true;
	}
	~NamedScope() {
		if (!on_) return;
		const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start_).count();
		std::fprintf(stderr, "[profile] %s %.1f ms\n", buffer_, ms);
	}
	NamedScope(const NamedScope&) = delete;
	NamedScope& operator=(const NamedScope&) = delete;

private:
	char buffer_[96] = {};
	bool on_ = false;
	std::chrono::steady_clock::time_point start_;
};

} // namespace ed::profile
