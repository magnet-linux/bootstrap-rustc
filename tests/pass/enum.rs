enum Maybe<T> { Empty, Just(T) }
fn choose<T>(x: Maybe<T>, fallback: T) -> T {
    match x {
        Maybe::Empty => fallback,
        Maybe::Just(y) => y,
    }
}
fn unpack(x: Maybe<i32>) -> i32 {
    let Maybe::Just(y) = x else { return -1; };
    y
}
fn main() {
    let x = 42;
    let y = 7;
    let r = choose(Maybe::Just(&x), &y);
    assert!(*r == 42);
    assert!(choose(Maybe::Empty, 5i16) == 5);
    assert!(choose(Maybe::Just(88), 11) == 88);
    assert!(unpack(Maybe::Just(42)) == 42);
    assert!(unpack(Maybe::Empty) == -1);
}
