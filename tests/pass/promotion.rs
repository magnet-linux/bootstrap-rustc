fn table() -> &'static [u64; 4] {
    &[10, 20, 30, 40]
}
fn value() -> &'static i64 {
    &-42
}
fn overwrite(n: i64) -> i64 {
    let a = [n; 64];
    a[7]
}
fn string(s: &str) -> &str { s }
fn main() {
    let a = table();
    let b = value();
    assert!(overwrite(99) == 99);
    assert!(a[2] == 30 && *b == -42);
    let _ = string(&"abc");
}
