#include "remote/latency.hpp"

#include <algorithm>
#include <format>

namespace ed::remote {

void LatencyMeter::add(int ms) {
	if (ms < 0) {
		lost_ = true;
	} else {
		lost_ = false;
		samples_.push_back(ms);
		if (samples_.size() > kSamples) samples_.erase(samples_.begin());
	}
	const Level now = level();
	stable_ = now == last_ ? stable_ + 1 : 0;
	last_ = now;
}

void LatencyMeter::reset() {
	samples_.clear();
	lost_ = false;
	stable_ = 0;
	last_ = Level::Unknown;
}

int LatencyMeter::median() const {
	if (samples_.empty()) return 0;
	std::vector<int> sorted = samples_;
	std::sort(sorted.begin(), sorted.end());
	return sorted[sorted.size() / 2];
}

LatencyMeter::Level LatencyMeter::level() const {
	if (lost_) return Level::Lost;
	if (samples_.empty()) return Level::Unknown;
	const int m = median();
	return m < kFairMs ? Level::Good : m < kSlowMs ? Level::Fair : Level::Slow;
}

std::string LatencyMeter::text() const {
	if (lost_) return "no answer";
	if (samples_.empty()) return {};
	return std::format("{} ms", median());
}

int LatencyMeter::interval_seconds(int stable) { return std::min(120, 30 * (1 + std::max(0, stable) / 3)); }

} // namespace ed::remote
