#[derive(PartialEq)]
enum Kind { Code(u8, u64), End }
#[derive(PartialEq)]
struct Key(Kind);
const A: Key = Key(Kind::Code(1, 2));
const B: Key = Key(Kind::End);
fn test(x: Key) -> u8 {
    match x { A => 1, B => 2, _ => 3 }
}
fn main() {
    assert!(test(Key(Kind::Code(1, 2))) == 1);
    assert!(test(Key(Kind::End)) == 2);
    assert!(test(Key(Kind::Code(1, 0))) == 3);
}
