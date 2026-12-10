#include "board/jobs.hpp"

#include <algorithm>
#include <chrono>

namespace ed::jobs {

namespace {

std::vector<Job>& all() {
	static std::vector<Job> jobs;
	return jobs;
}

std::vector<std::function<void()>>& listeners() {
	static std::vector<std::function<void()>> l;
	return l;
}

void changed() {
	for (const auto& l : listeners()) l();
}

} // namespace

double now() { return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count(); }

void set(Job job) {
	auto& v = all();
	auto it = std::find_if(v.begin(), v.end(), [&](const Job& j) { return j.id == job.id; });
	if (it == v.end()) v.push_back(std::move(job));
	else *it = std::move(job);
	changed();
}

const Job* find(const std::string& id) {
	for (const Job& j : all()) {
		if (j.id == id) return &j;
	}
	return nullptr;
}

void remove(const std::string& id) {
	if (std::erase_if(all(), [&](const Job& j) { return j.id == id; })) changed();
}

const std::vector<Job>& list(double keep) {
	const double t = now();
	std::erase_if(all(), [&](const Job& j) { return j.ended > 0.0 && t - j.ended > keep; });
	return all();
}

void on_change(std::function<void()> listener) { listeners().push_back(std::move(listener)); }

} // namespace ed::jobs
