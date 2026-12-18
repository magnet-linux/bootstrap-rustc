struct Num(i32);
struct Wrapper<T>(T);
trait Get { fn get(&self) -> i32; }
impl Get for Num { fn get(&self) -> i32 { self.0 } }
trait Factory { fn make(&self) -> Wrapper<impl Get>; }
impl Factory for i32 {
    fn make(&self) -> Wrapper<impl Get> {
        Wrapper(Num(*self))
    }
}
fn main() {
    let value = 42i32.make().0;
    assert!(value.get() == 42);
}
