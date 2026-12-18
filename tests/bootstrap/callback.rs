#![no_std]

trait Handler { fn handle(&mut self, x: u8) -> (u8, u32); }

impl<F: FnMut(u8) -> (u8, u32)> Handler for F {
    fn handle(&mut self, x: u8) -> (u8, u32) { self(x) }
}

fn call(mut f: impl Handler) -> (u8, u32) { f.handle(3) }

fn main() {
    let mut total = 0u8;
    let mut f = |n: u8| {
        total += n;
        (n, total.into())
    };
    assert!(call(&mut f) == (3, 3));
    assert!(call(&mut f) == (3, 6));
}
