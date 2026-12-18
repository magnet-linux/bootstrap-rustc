fn offset(mode: i32, n: i32) -> i32 {
    let adjust = match mode {
        0 => |x: i32| x + 2,
        1 => { |x: i32| x * 2 }
        _ => |x: i32| x,
    };
    adjust(n)
}
fn main() {
    assert!(offset(0, 40) == 42);
    assert!(offset(1, 21) == 42);
    assert!(offset(2, 42) == 42);
}
