fn main() {
    let (mut a, mut b) = (42, 17);
    (b, (a, ..)) = (a, (b, 5));
    assert!(a == 17 && b == 42);
    (_, a) = (10, b);
    assert!(a == b);
}
