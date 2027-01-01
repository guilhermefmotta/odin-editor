#include <cstdio>
#include "shape.hpp"

static void report(const geo::Shape& s) {
	std::printf("%f\n", s.area());
}

int main() {
	geo::Square sq(3);
	report(sq);
	return 0;
}
