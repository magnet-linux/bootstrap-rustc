enum Color { Green, Red }

macro_rules! choose {
    ($name:ty, $variant:ident) => {{
        use $name::*;
        $variant
    }}
}

fn main() {
    match choose!(Color, Green) {
        Color::Green => (),
        Color::Red => assert!(false),
    }
}
