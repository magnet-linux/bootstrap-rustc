fn compare(x: i8, y: u8) -> i32 {
    let a = if x < 0 { x >> 2 } else { x + 1 };
    let b = if y > 200 { y >> 2 } else { y - 1 };
    if a == -32 && b >= 60 { return 42; }
    (a as i32) * 100 + (b as i32)
}

fn update(a: &mut i64, b: i64) -> i64 {
    let old = *a;
    *a = if b == 3 { old - b } else { old + b };
    old ^ *a
}

fn main() {
    assert!(compare(-128, 255) == 42);
    assert!(compare(-19, 130) == -371);
    assert!(compare(7, 239) == 859);
    let mut x = 123i64;
    assert!(update(&mut x, 3) == 3);
    assert!(update(&mut x, 18) == 242);
    assert!(x == 138);
}
