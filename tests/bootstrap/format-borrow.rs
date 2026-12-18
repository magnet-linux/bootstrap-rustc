use std::sync::atomic::{AtomicUsize, Ordering};

static DROPS: AtomicUsize = AtomicUsize::new(0);

#[derive(Debug)]
struct Value(u8);
impl Drop for Value {
    fn drop(&mut self) { DROPS.fetch_add(1, Ordering::SeqCst); }
}

fn main() {
    {
        let text = std::fmt::format(format_args!("{0:?} {0:?}", Value(1)));
        assert!(text == "Value(1) Value(1)");
        assert!(DROPS.load(Ordering::SeqCst) == 1);
        let args = format_args!("{:?}", Value(2));
        assert!(DROPS.load(Ordering::SeqCst) == 1);
        assert!(std::fmt::format(args) == "Value(2)");
    }
    assert!(DROPS.load(Ordering::SeqCst) == 2);
}
