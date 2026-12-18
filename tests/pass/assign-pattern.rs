struct Number { digits: [i32; 3], exp: i32, other: bool }
fn main() {
    let mut a = 3;
    let mut b = 5;
    let exp;
    Number { digits: [a, .., b], exp, .. } =
        Number { digits: [b, 99, a], exp: 10, other: true };
    assert!(a == 5 && b == 3 && exp == 10);
}
