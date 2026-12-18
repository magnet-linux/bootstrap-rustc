#![no_std]
fn less<T: Ord>(a: &T, b: &&T) -> bool {
    a < b && Some(a) != Some(b)
}
fn main() {
    assert!(less(&1u32, &&42));
    assert!(!less(&3u32, &&3));
}
