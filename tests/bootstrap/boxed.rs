#![feature(deref_patterns)]
use std::cell::Cell;

struct Guard<'a>(&'a Cell<i32>, i32);

impl Drop for Guard<'_> {
    fn drop(&mut self) {
        self.0.set(self.0.get() + self.1);
    }
}

fn main() {
    let n = Cell::new(0);
    let (a, b);
    {
        let boxed = Box::new(Guard(&n, 1));
        a = *boxed;
        let pair = Box::new((Guard(&n, 2), Guard(&n, 4)));
        b = (*pair).0;
        assert!(n.get() == 0);
    }
    assert!(n.get() == 4);
    drop(a);
    assert!(n.get() == 5);
    drop(b);
    assert!(n.get() == 7);

    let value = Some(Box::new((Guard(&n, 8), 12)));
    match value {
        Some((ref guard, i)) => {
            assert!(guard.1 + i == 20);
            assert!(n.get() == 7);
        }
        None => panic!(),
    }
    drop(value);
    assert!(n.get() == 15);
    let mut items = vec![10, 20, 30];
    match items {
        [first, .., ref mut last] => *last += first,
        _ => panic!(),
    }
    assert!(items[2] == 40);
}
