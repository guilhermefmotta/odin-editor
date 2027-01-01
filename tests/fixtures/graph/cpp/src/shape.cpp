#include "shape.hpp"

namespace geo {
double Square::area() const {
	return twice(side_) * side_ / 2;
}

double twice(double x) {
	return x * 2;
}
}
