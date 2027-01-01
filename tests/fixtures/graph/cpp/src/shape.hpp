#pragma once
#include <string>

namespace geo {
class Shape {
public:
	virtual ~Shape() = default;
	virtual double area() const = 0;
};

class Square : public Shape {
public:
	explicit Square(double s) : side_(s) {}
	double area() const override;
private:
	double side_;
};

double twice(double x);
}
