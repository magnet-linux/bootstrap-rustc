trait Delegate { type Context; }
struct Graph<D: Delegate<Context = X>, X = <D as Delegate>::Context>(D, X);
impl<D: Delegate<Context = X>, X> Graph<D> {
    fn pair(d: D, x: X) -> Self { Self(d, x) }
    fn new(d: D, x: X) -> Self { Self::pair(d, x) }
}
struct Id;
impl Delegate for Id { type Context = i32; }
fn main() { assert!(Graph::<Id>::new(Id, 42).1 == 42); }
