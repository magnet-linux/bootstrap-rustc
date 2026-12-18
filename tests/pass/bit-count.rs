#![feature(intrinsics)]
#![allow(internal_features)]

#[rustc_intrinsic]
const fn ctlz<T>(x: T) -> u32;
#[rustc_intrinsic]
const fn cttz<T>(x: T) -> u32;

fn count(x: u128, a: u32, b: u32, c: u32, d: u32) -> u32 {
    let leading = ctlz(x);
    let trailing = cttz(x);
    leading + trailing * 1000 + a + b * c + d
}

fn main() {
    assert!(count(0, 1, 2, 3, 4) == 128139);
    assert!(count(1u128 << 101, 2, 3, 4, 5) == 101045);
    assert!(count((1u128 << 93) | 8, 9, 8, 7, 6) == 3105);
}
