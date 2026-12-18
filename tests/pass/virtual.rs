trait Value {
    fn value(&self) -> i32;
    fn twice(&self) -> i32 { self.value() * 2 }
}
struct Counter(i32);
impl Value for Counter {
    fn value(&self) -> i32 { self.0 }
}
fn read(v: &dyn Value) -> i32 {
    v.twice() + v.value()
}
fn main() {
    let count = Counter(7);
    assert!(read(&count) == 21);
}
