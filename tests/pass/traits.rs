trait Get {
    type Output;
    fn get(&self) -> Self::Output;
    fn is_empty(&self) -> bool { false }
}
struct Word(i32);
impl Word {
    fn new(n: i32) -> Self { Self(n + 1) }
}
impl Get for Word {
    type Output = i32;
    fn get(&self) -> Self::Output { self.0 }
}
fn read<T: Get>(s: &T) -> T::Output { s.get() }
fn main() {
    let v = Word::new(41);
    assert!(read(&v) == 42);
    assert!(v.get() == 42);
    assert!(!v.is_empty());
}
