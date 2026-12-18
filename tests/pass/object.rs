trait Read { fn value(&self) -> i32; }
trait More { fn plus_one(&self) -> i32; }
struct Counter(i32);
impl Read for Counter { fn value(&self) -> i32 { self.0 } }
impl More for dyn Read + '_ {
    fn plus_one(&self) -> i32 { self.value() + 1 }
}
fn read(x: &dyn Read) -> i32 { x.plus_one() }
fn main() { assert!(read(&Counter(41)) == 42); }
