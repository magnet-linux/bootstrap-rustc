use std::sync::atomic::{AtomicUsize, Ordering};

static DROPS: AtomicUsize = AtomicUsize::new(0);

struct Text(String);

impl Drop for Text {
    fn drop(&mut self) { DROPS.fetch_add(1, Ordering::SeqCst); }
}

impl std::ops::Deref for Text {
    type Target = str;
    fn deref(&self) -> &str { &self.0 }
}

fn main() {
    {
        let s: &str = &Text(12.5f64.to_string());
        assert!(DROPS.load(Ordering::SeqCst) == 0);
        assert!(s.parse::<f64>().unwrap() == 12.5);
        let b = &*Box::new(Text(String::from("box")));
        assert!(b.0.len() == 3);
        assert!(DROPS.load(Ordering::SeqCst) == 0);
    }
    assert!(DROPS.load(Ordering::SeqCst) == 2);
}
