// error: cannot infer type
struct Bag<T>(T);
fn empty<T>() -> *const Bag<T> { 0 as *const Bag<T> }
fn main() {
    let _ptr = empty();
}
