use std::pin::pin;
use std::cell::Cell;

struct Value<'a>(&'a Cell<i32>);
impl Drop for Value<'_> {
    fn drop(&mut self) { self.0.set(9); }
}
fn main() {
    let state = Cell::new(7);
    {
        let p = pin!(Value(&state));
        assert!(p.as_ref().get_ref().0.get() == 7);
        assert!(state.get() == 7);
    }
    assert!(state.get() == 9);
}
