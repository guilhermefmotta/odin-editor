use crate::Area;

pub struct Circle {
    pub r: f64,
}

impl Area for Circle {
    fn area(&self) -> f64 {
        3.14 * self.r * self.r
    }
}

impl Circle {
    pub fn new(r: f64) -> Self {
        Circle { r }
    }
}
