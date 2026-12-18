trait Count<T> {
    type Output;
}
struct Id;
impl<T> Count<T> for Id { type Output = T; }
trait Pair<A, B> { fn pair(self, a: A, b: B) -> u32; }
struct Add;
impl Pair<u32, u32> for Add { fn pair(self, a: u32, b: u32) -> u32 { a + b } }
fn test<F, C>(f: F, x: C::Output) -> u32
where F: Pair<u32, C::Output>, C: Count<u32> {
    f.pair(38, x)
}
fn main() { assert!(test::<Add, Id>(Add, 4) == 42); }
