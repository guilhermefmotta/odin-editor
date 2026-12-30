// The Team map's layout (team/team_map_model): every bot has a place, none covers another or Maestro.
#include "team/team_map_model.hpp"

#include <cmath>
#include <cstdio>

using namespace ed::teammap;

static int checks = 0, failures = 0;
#define CHECK(x) \
	do { \
		++checks; \
		if (!(x)) { \
			++failures; \
			std::printf("%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #x); \
		} \
	} while (0)

int main() {
	for (const float aspect : { 0.6f, 1.0f, 1.6f, 3.0f }) {
		for (size_t n = 0; n <= 90; ++n) {
			const Layout m = arrange(n, aspect);
			CHECK(m.spots.size() == n);
			bool apart = true, off_centre = true, inside = true, in_order = true;
			for (size_t i = 0; i < m.spots.size(); ++i) {
				const Spot& a = m.spots[i];
				for (size_t j = i + 1; j < m.spots.size(); ++j)
					apart = apart && (std::abs(a.x - m.spots[j].x) >= kCellW || std::abs(a.y - m.spots[j].y) >= kCellH);
				off_centre = off_centre && (std::abs(a.x) >= (kCellW + kCentreW) * 0.5f || std::abs(a.y) >= (kCellH + kCentreH) * 0.5f);
				inside = inside && std::abs(a.x) + kCellW * 0.5f <= m.width * 0.5f + 0.01f && std::abs(a.y) + kCellH * 0.5f <= m.height * 0.5f + 0.01f;
				if (i > 0) in_order = in_order && a.ring >= m.spots[i - 1].ring;
			}
			CHECK(apart);
			CHECK(off_centre);
			CHECK(inside);
			CHECK(in_order);
		}
	}
	// a small team fits a usual sheet whole; a big one pans, and never past its edge
	float px = 500.0f, py = -500.0f;
	const Place small = fit(arrange(6, 1.6f), 1100, 700, px, py);
	CHECK(!small.overflows && px == 0.0f && py == 0.0f && small.x == 550.0f && small.y == 350.0f && small.scale >= 0.72f);
	px = 1e6f;
	py = -1e6f;
	const Layout many = arrange(80, 1.6f);
	const Place big = fit(many, 900, 560, px, py);
	CHECK(big.overflows);
	CHECK(big.x - many.width * 0.5f * big.scale <= 20.0f && big.x - many.width * 0.5f * big.scale >= 0.0f); // its left edge is in sight
	CHECK(big.y + many.height * 0.5f * big.scale >= 540.0f && big.y + many.height * 0.5f * big.scale <= 560.0f);
	std::printf("%d checks, %d failures\n", checks, failures);
	return failures ? 1 : 0;
}
