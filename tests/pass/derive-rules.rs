#![feature(macro_derive)]

macro_rules! First {
    derive() (
        enum $name:ident { $first:ident $(, $rest:ident)* }
    ) => {
        impl $name {
            fn first() -> Self { $name::$first }
        }
    };
}

#[derive(First)]
enum Key { Start, Middle, End }

fn main() {
    match Key::first() {
        Key::Start => (),
        _ => panic!(),
    }
}
