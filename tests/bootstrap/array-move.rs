#![no_std]

use core::cell::Cell;

struct Guard<'a>(&'a Cell<u32>, u32);
impl Drop for Guard<'_> {
    fn drop(&mut self) { self.0.set(self.0.get() + self.1); }
}

fn main() {
    let total = Cell::new(0);
    let [g] = [Guard(&total, 1)];
    assert!(total.get() == 0);
    drop(g);
    assert!(total.get() == 1);
    {
        let guards = [Guard(&total, 2), Guard(&total, 4), Guard(&total, 8), Guard(&total, 16)];
        match guards {
            [a, ..] if a.1 == 99 => panic!(),
            [_, mid @ .., z] => {
                let [x, y] = mid;
                drop(y);
                assert!(total.get() == 9);
                core::mem::forget(x);
                drop(z);
            }
        }
        assert!(total.get() == 25);
    }
    assert!(total.get() == 27);
}
