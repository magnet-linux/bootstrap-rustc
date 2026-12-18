fn add(n: i32) -> i32 { n + 1 }
fn callback() -> &'static fn(i32) -> i32 { &(add as _) }
fn scratch(n: i32) -> i32 {
    let xs = [n; 32];
    xs[5]
}
fn main() {
    let f = callback();
    assert!(scratch(3) == 3);
    assert!(f(41) == 42);
}
