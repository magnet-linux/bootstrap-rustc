trait Family {
    type Item;
}
struct U16;
impl Family for U16 {
    type Item = u16;
}
struct Wrap<T>(T);
trait Read<F: Family> {
    fn read(self, _: F) -> F::Item;
}
impl<F> Read<F> for Wrap<F::Item> where F: Family {
    fn read(self, _: F) -> F::Item { self.0 }
}
fn main() {
    let n = <Wrap<u16> as Read<U16>>::read(Wrap(500), U16);
    assert!(n == 500);
}
