#![no_std]

use core::sync::atomic::{AtomicUsize, Ordering};

static DROPS: AtomicUsize = AtomicUsize::new(0);
struct Guard;
impl Drop for Guard {
    fn drop(&mut self) { DROPS.fetch_add(1, Ordering::SeqCst); }
}

fn choose(which: bool) {
    DROPS.store(0, Ordering::SeqCst);
    {
        let borrowed = if which { &Guard } else { &Guard };
        assert!(DROPS.load(Ordering::SeqCst) == 0);
        let _ = borrowed;
    }
    assert!(DROPS.load(Ordering::SeqCst) == 1);
}

fn main() {
    choose(true);
    choose(false);
}
