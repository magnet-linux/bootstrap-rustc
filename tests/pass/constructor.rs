enum Choice { None, Number(u32) }
struct Value(u16);
fn wrap<T>(n: u32, make: fn(u32) -> T) -> T { make(n) }
fn main() {
    let value = wrap(42, Choice::Number);
    match value {
        Choice::Number(n) => assert!(n == 42),
        Choice::None => assert!(false),
    }
    let make = Value as fn(u16) -> Value;
    assert!(make(13).0 == 13);
}
