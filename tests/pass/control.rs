fn fib(n: i32) -> i32 {
    if n < 2 { n } else { fib(n - 2) + fib(n - 1) }
}
fn main() {
    assert!(fib(10) == 55);
    let mut x = 0;
    let mut y = 1;
    while x != 6 {
        x += 1;
        if x == 4 { continue; }
        y *= x;
    }
    assert!(y == 180);
    let answer = loop {
        if y < 8 { break y; }
        y /= 3;
    };
    assert!(answer == 6);
    assert!(true || fib(40) == 0);
}
