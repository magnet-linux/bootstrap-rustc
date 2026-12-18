#![no_std]
use core::sync::atomic::{AtomicUsize, Ordering};

static DROPS: AtomicUsize = AtomicUsize::new(0);

struct Guard(usize);
impl Drop for Guard {
    fn drop(&mut self) {
        let current = DROPS.load(Ordering::SeqCst);
        DROPS.store(10 * current + self.0, Ordering::SeqCst);
    }
}

fn accept(_: Guard, _: Guard, _: ()) {}

fn call(arg: Option<()>) -> Option<()> {
    accept(Guard(1), Guard(2), arg?);
    Some(())
}

fn pair(arg: Option<()>) -> Option<(Guard, ())> {
    Some((Guard(3), arg?))
}

fn main() {
    assert!(call(None).is_none());
    assert!(DROPS.load(Ordering::SeqCst) == 21);
    assert!(pair(None).is_none());
    assert!(DROPS.load(Ordering::SeqCst) == 213);
    let _empty = [Guard(4); 0];
    assert!(DROPS.load(Ordering::SeqCst) == 2134);

    let value = pair(Some(())).unwrap();
    assert!(DROPS.load(Ordering::SeqCst) == 2134);
    core::mem::drop(value);
    assert!(DROPS.load(Ordering::SeqCst) == 21343);
}
