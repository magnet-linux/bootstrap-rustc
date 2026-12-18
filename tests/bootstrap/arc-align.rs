use std::sync::Arc;
use std::sync::atomic::{AtomicU32, Ordering};

static DROPS: AtomicU32 = AtomicU32::new(0);

trait Read { fn value(&self) -> u32; }

#[repr(align(64))]
struct Value(u32);
impl Read for Value {
    fn value(&self) -> u32 { self.0 }
}
impl Drop for Value {
    fn drop(&mut self) { DROPS.fetch_add(self.0, Ordering::SeqCst); }
}

struct Header<T: ?Sized> { id: u32, payload: T }

fn main() {
    let a: Arc<dyn Read> = Arc::new(Value(12));
    assert!(a.value() == 12);
    drop(a);
    assert!(DROPS.load(Ordering::SeqCst) == 12);

    let h: Box<Header<dyn Read>> = Box::new(Header { id: 4, payload: Value(30) });
    assert!(h.id == 4 && h.payload.value() == 30);
    assert!(std::mem::size_of_val(&*h) == 128);
    drop(h);
    assert!(DROPS.load(Ordering::SeqCst) == 42);
}
