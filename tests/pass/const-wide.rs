const HIGH: u128 = 1u128 << 108;
fn value<const N: u128>() -> u128 { N }
fn low<const N: i128>() -> i128 { N }
fn main() {
    assert!(value::<HIGH>() == HIGH);
    assert!(value::<{ HIGH + 7 }>() == (1u128 << 108) + 7);
    assert!(low::<{ -(1i128 << 105) }>() < -42i128);
}
