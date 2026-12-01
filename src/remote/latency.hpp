// The connection's latency (docs/remote.md, "Latency"): a `ping` round trip now and then while
// connected (30 s, backing off to 2 min while it stays the same), the median of the last few in
// the target pill's tooltip, amber when slow. Pure code.
#pragma once

#include <string>
#include <vector>

namespace ed::remote {

class LatencyMeter {
public:
	enum class Level { Unknown, Good, Fair, Slow, Lost };
	static constexpr int kFairMs = 150, kSlowMs = 300;
	static constexpr size_t kSamples = 5;

	// a round trip in ms; < 0: no answer
	void add(int ms);
	void reset();
	bool known() const { return !samples_.empty() || lost_; }
	// the median of the last samples (0 when none)
	int median() const;
	Level level() const;
	// "42 ms", "no answer", "" when unknown
	std::string text() const;
	// how many samples in a row stayed at the same level (the next ping waits longer)
	int stable() const { return stable_; }
	// seconds to the next ping after `stable` unchanged samples: 30 s, up to 120 s
	static int interval_seconds(int stable);

private:
	std::vector<int> samples_;
	bool lost_ = false;
	int stable_ = 0;
	Level last_ = Level::Unknown;
};

} // namespace ed::remote
