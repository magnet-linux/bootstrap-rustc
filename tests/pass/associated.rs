#![feature(associated_type_defaults)]
trait Family {
    type Item;
    type Pair<T> = (Self::Item, T);
}
struct Key(u32);
struct Index(u32);
impl Family for Key { type Item = Key; }
impl Family for Index { type Item = u32; type Pair<T> = (T, u32); }
fn first(x: <Key as Family>::Pair<u8>) -> u32 { x.0.0 }
fn second(x: <Index as Family>::Pair<u16>) -> u32 { x.1 }
fn main() {
    assert!(first((Key(12), 2)) == 12);
    assert!(second((11, 42)) == 42);
}
