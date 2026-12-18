unsafe extern "C" {
    fn sqrt(x: f64) -> f64;
    fn fmaf(x: f32, y: f32, z: f32) -> f32;
}

fn pair(a: f64, b: i32) -> (f64, i32) {
    (a * 2.0, b + 1)
}

const HALF: f32 = (6u64 as f32) / 12.0;

fn main() {
    let a = unsafe { sqrt(144.0) };
    let b = unsafe { fmaf(3.0, 4.0, -0.5) };
    assert!(a == 12.0 && b == 11.5);
    let (x, y) = pair(b as f64 - HALF as f64, 9);
    assert!(x == 22.0 && y == 10);
    assert!((23.0 % 8.0) == 7.0);
    assert!((1.0e20 as i32) == 2147483647);
    assert!((-300.0 as i8) == -128);
    assert!((-1.25 as u8) == 0);
    let n = 0.0 / 0.0;
    assert!(n != n && !(n < 0.0) && !(n >= 0.0));
    assert!((n as u64) == 0);
    assert!((n as i128) == 0);
    let big = 1u128 << 127;
    assert!((big as f32 as u128) == big);
    assert!((1.0e50 as u128) == !0u128);
    let neg = -(1i128 << 100);
    assert!((neg as f64 as i128) == neg);
    let u = 0xf000000000000000u64;
    assert!((u as f64 as u64) == u);
}
