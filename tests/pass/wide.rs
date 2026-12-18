fn main() {
    let n = 0x123456789abcdef0fedcba9876543210u128;
    assert!(n >> 64 == 0x123456789abcdef0);
    assert!(n as u64 == 0xfedcba9876543210);
    assert!(1u128 << 100 > 1u128 << 65);
    assert!((-2i128 << 96) >> 95 == -4);
    let a = (1u128 << 65) + 3;
    assert!(a * 7 / 7 == a);
    assert!(a * 7 % 7 == 0);
    assert!((1u128 << 64) - 1 == 0xffffffffffffffff);
}
