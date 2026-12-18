#![no_std]
use core::sync::atomic::{AtomicUsize, Ordering};

static DROPS: AtomicUsize = AtomicUsize::new(0);

struct Guard(usize);
impl Drop for Guard {
    fn drop(&mut self) { DROPS.fetch_add(self.0, Ordering::SeqCst); }
}

fn check(choice: bool) {
    DROPS.store(0, Ordering::SeqCst);
    {
        let (args, expected) = match choice {
            true => {
                let _local = Guard(1);
                (&[Guard(2)][..], 2)
            }
            false => {
                let _local = Guard(1);
                (&[Guard(3)][..], 3)
            }
        };
        assert!(DROPS.load(Ordering::SeqCst) == 1);
        assert!(args[0].0 == expected);
    }
    assert!(DROPS.load(Ordering::SeqCst) == if choice { 3 } else { 4 });
}

fn main() {
    check(true);
    check(false);
    DROPS.store(0, Ordering::SeqCst);
    {
        let n = &[Guard(4)][0].0;
        assert!(DROPS.load(Ordering::SeqCst) == 0);
        assert!(*n == 4);
    }
    assert!(DROPS.load(Ordering::SeqCst) == 4);
}
