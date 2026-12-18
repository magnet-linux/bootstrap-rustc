#![feature(gen_blocks, iter_macro, coroutines)]
use std::cell::Cell;

struct Guard<'a>(&'a Cell<u32>);

impl Drop for Guard<'_> {
    fn drop(&mut self) {
        self.0.set(self.0.get() + 1);
    }
}

fn count(limit: &Cell<i32>) -> impl Iterator<Item = i32> {
    gen {
        let mut i = 0;
        while i < limit.get() {
            yield i;
            i += 1;
        }
        limit.set(-1);
    }
}

fn main() {
    let n = Cell::new(1);
    let mut it = count(&n);
    assert_eq!(it.next(), Some(0));
    n.set(2);
    assert_eq!(it.next(), Some(1));
    assert_eq!(it.next(), None);
    assert_eq!(n.get(), -1);

    let drops = Cell::new(0);
    let owned = Guard(&drops);
    let mut it = gen move {
        let _a = owned;
        let _b = Guard(_a.0);
        for i in 1..4 {
            yield i;
            yield i * 10;
        }
    };
    assert_eq!(drops.get(), 0);
    assert_eq!(it.next(), Some(1));
    assert_eq!(it.next(), Some(10));
    assert_eq!(it.next(), Some(2));
    assert_eq!(drops.get(), 0);
    drop(it);
    assert_eq!(drops.get(), 2);
    let mut from_closure = std::iter::iter!(|| { yield 42; })();
    assert_eq!(from_closure.next(), Some(42));
    assert_eq!(from_closure.next(), None);
}
