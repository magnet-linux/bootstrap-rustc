fn sum(a: i32, b: i32, c: i32, d: i32, e: i32, f: i32, g: i32, h: i32) -> i32 {
    a + b + c + d + e + f + g + h
}

#[repr(align(64))]
struct Aligned(i32);

fn aligned(a: i32, b: i32, c: i32, d: i32, e: i32, f: i32, g: i32, h: i32) -> i32 {
    let x = Aligned(g);
    assert!(&x as *const Aligned as usize % 64 == 0);
    sum(a, b, c, d, e, f, x.0, h)
}

fn main() {
    assert!(sum(1,2,3,4,5,6,7,8) == 36);
    assert!(aligned(8,7,6,5,4,3,2,1) == 36);
}
