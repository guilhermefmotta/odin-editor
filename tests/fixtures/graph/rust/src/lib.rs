mod shapes;
use crate::shapes::Circle;

pub trait Area {
    fn area(&self) -> f64;
}

pub fn total(c: &Circle) -> f64 {
    c.area() + helper()
}

fn helper() -> f64 {
    1.0
}
