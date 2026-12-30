#include "team/team_map_model.hpp"

#include <algorithm>
#include <cmath>

namespace ed::teammap {

namespace {

constexpr float kTau = 6.28318530718f;
constexpr float kMinScale = 0.72f, kMaxScale = 1.2f, kEdge = 14.0f;

bool touch(const Spot& a, const Spot& b) { return std::abs(a.x - b.x) < kCellW && std::abs(a.y - b.y) < kCellH; }

bool on_centre(const Spot& a) { return std::abs(a.x) < (kCellW + kCentreW) * 0.5f && std::abs(a.y) < (kCellH + kCentreH) * 0.5f; }

// n points on an ellipse at equal steps along it, the first one at the top
std::vector<Spot> around(size_t n, float rx, float ry, float turn, int ring) {
	constexpr int kSteps = 720;
	std::vector<float> length(kSteps + 1, 0.0f);
	const auto at = [&](int i) {
		const float a = kTau * (static_cast<float>(i) / kSteps) - kTau / 4.0f;
		return Spot{ std::cos(a) * rx, std::sin(a) * ry, ring };
	};
	for (int i = 1; i <= kSteps; ++i) {
		const Spot p = at(i - 1), q = at(i);
		length[static_cast<size_t>(i)] = length[static_cast<size_t>(i - 1)] + std::hypot(q.x - p.x, q.y - p.y);
	}
	std::vector<Spot> out;
	for (size_t k = 0; k < n; ++k) {
		const float want = length.back() * std::fmod((static_cast<float>(k) + turn) / static_cast<float>(n), 1.0f);
		const auto it = std::lower_bound(length.begin(), length.end(), want);
		out.push_back(at(static_cast<int>(it - length.begin())));
	}
	return out;
}

} // namespace

Layout arrange(size_t bots, float aspect) {
	Layout out;
	aspect = std::clamp(aspect, 1.0f, 2.2f);
	int ring = 0;
	while (out.spots.size() < bots) {
		++ring;
		const float ry = (kCentreH + kCellH) * 0.5f + 14.0f + static_cast<float>(ring - 1) * (kCellH + 12.0f);
		const float rx = std::max((kCentreW + kCellW) * 0.5f + 20.0f + static_cast<float>(ring - 1) * (kCellW + 16.0f), ry * aspect);
		// as many as fit without touching each other, the ring inside or Maestro
		std::vector<Spot> placed;
		for (size_t n = bots - out.spots.size(); n > 0 && placed.empty(); --n) {
			if (static_cast<float>(n) * kCellH * 0.8f > kTau * std::max(rx, ry)) continue;
			for (const float turn : { 0.0f, 0.5f, 0.25f }) {
				std::vector<Spot> tried = around(n, rx, ry, turn, ring);
				bool free = true;
				for (size_t i = 0; i < tried.size() && free; ++i) {
					free = !on_centre(tried[i]);
					for (size_t j = i + 1; j < tried.size() && free; ++j) free = !touch(tried[i], tried[j]);
					for (const Spot& s : out.spots) free = free && !touch(tried[i], s);
				}
				if (!free) continue;
				placed = std::move(tried);
				break;
			}
		}
		out.spots.insert(out.spots.end(), placed.begin(), placed.end());
	}
	out.width = kCentreW;
	out.height = kCentreH;
	for (const Spot& s : out.spots) {
		out.width = std::max(out.width, 2.0f * std::abs(s.x) + kCellW);
		out.height = std::max(out.height, 2.0f * std::abs(s.y) + kCellH);
	}
	return out;
}

Place fit(const Layout& map, float view_w, float view_h, float& pan_x, float& pan_y) {
	Place p;
	const float w = map.width + kEdge * 2.0f, h = map.height + kEdge * 2.0f;
	p.scale = std::clamp(std::min(view_w / w, view_h / h), kMinScale, kMaxScale);
	const float over_x = std::max(0.0f, w * p.scale - view_w) * 0.5f, over_y = std::max(0.0f, h * p.scale - view_h) * 0.5f;
	p.overflows = over_x > 0.5f || over_y > 0.5f;
	pan_x = std::clamp(pan_x, -over_x, over_x);
	pan_y = std::clamp(pan_y, -over_y, over_y);
	p.x = view_w * 0.5f + pan_x;
	p.y = view_h * 0.5f + pan_y;
	return p;
}

} // namespace ed::teammap
