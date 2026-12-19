#![no_std]
use core::num::NonZeroU32;
use core::ptr::NonNull;

fn choose(p: NonNull<u32>, yes: bool) -> Option<NonNull<u32>> {
    if yes { Some(p) } else { None }
}

fn main() {
    let mut x = 17;
    let p = NonNull::from(&mut x);
    assert!(choose(p, false).is_none());
    let value = unsafe { *choose(p, true).unwrap().as_ptr() };
    assert!(NonZeroU32::new(value).unwrap().get() == 17);
    assert!(NonZeroU32::new(0).is_none());
}
