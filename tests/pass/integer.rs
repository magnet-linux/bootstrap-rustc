fn add(a: u8, b: u8) -> u8 { a + b }
fn main() {
    assert!(add(255, 3) == 2);
    assert!(0b1011_0101u8 & 0xf == 5);
    assert!(-23i32 / 5 == -4);
    assert!(-23i32 % 5 == -3);
    assert!((-5i8 as i64) < -3);
    assert!((0x8000u16 >> 15) == 1);
    assert!((-41i64 >> 2) == -11);
    assert!(!false);
    assert!(!1u8 == 254);
}
