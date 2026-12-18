struct Small;
struct Large;
trait Slot<C> { fn slot(self) -> Self; }
impl<T: Copy> Slot<Small> for T { fn slot(self) -> Self { self } }
impl Slot<Large> for String { fn slot(self) -> Self { self } }

fn place<T: Slot<C>, C>(value: T) -> T { value.slot() }
struct Table { values: Vec<(u16, u32)> }
fn table(xs: &[u8]) -> Table {
    let values = xs.iter().map(|&i| {
        let value = place((i.into(), i.into()));
        value
    }).collect();
    Table { values }
}
fn main() {
    let t = table(&[5, 11]);
    assert_eq!(t.values[1], (11, 11));
}
