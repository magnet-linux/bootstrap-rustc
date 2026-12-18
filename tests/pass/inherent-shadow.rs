struct Value;
impl Value {
    fn read(&self) -> i32 { 1 }
}
fn outer() -> i32 {
    Value.read()
}
fn main() {
    impl Value {
        fn read(&self) -> i32 { 2 }
    }
    struct Value;
    assert!(Value.read() == 2);
    assert!(outer() == 1);
}
