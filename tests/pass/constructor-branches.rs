enum Choice { A(i32), B(i32), C(i32) }
fn make(x: i32) -> Choice {
    let ctor = if x == 1 { Choice::A } else if x == 2 { Choice::B } else { Choice::C };
    ctor(x)
}
fn main() {
    assert!(match make(2) { Choice::B(n) => n == 2, _ => false });
}
