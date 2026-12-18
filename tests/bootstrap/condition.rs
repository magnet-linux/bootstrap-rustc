#![no_std]
use core::cell::Cell;

struct Guard<'a>(&'a Cell<bool>);
impl Drop for Guard<'_> {
    fn drop(&mut self) { self.0.set(false); }
}
impl Guard<'_> {
    fn test(&self) -> bool { true }
    fn value(&self, ok: bool) -> Option<i32> {
        if ok { Some(7) } else { None }
    }
}
fn lock(flag: &Cell<bool>) -> Guard<'_> {
    assert!(!flag.replace(true));
    Guard(flag)
}
fn main() {
    let held = Cell::new(false);
    if let Some(_) = lock(&held).value(false) {
        panic!()
    } else {
        let _again = lock(&held);
    }
    if let Some(x) = lock(&held).value(true) {
        assert!(held.get() && x == 7);
    }
    if lock(&held).test() && lock(&held).test() {
        assert!(!held.get());
    }
    if let Some(x) = lock(&held).value(true) && x == 0 {
        panic!()
    } else {
        assert!(!held.get());
    }
    // A match scrutinee still lives through the selected arm.
    match lock(&held).value(false) {
        None => assert!(held.get()),
        Some(_) => panic!(),
    }
    assert!(!held.get());
}
