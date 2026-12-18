#![no_std]
struct Guard<'a>(&'a mut i32, i32);
impl Drop for Guard<'_> {
    fn drop(&mut self) { *self.0 += self.1; }
}
fn main() {
    let mut n = 0;
    unsafe {
        let mut x = core::mem::ManuallyDrop::new(Guard(&mut n, 2));
        core::mem::ManuallyDrop::drop(&mut x);
    }
    assert!(n == 2);
    {
        let _a = Guard(&mut n, 3);
    }
    assert!(n == 5);
    core::mem::drop(Some(Guard(&mut n, 4)));
    assert!(n == 9);
    let z = Guard(&mut n, 5);
    let moved = z;
    core::mem::drop(moved);
    assert!(n == 14);
    assert!(early_return(&mut n).is_none());
    assert!(n == 22);
    partial_move();
}

fn early_return(n: &mut i32) -> Option<()> {
    let _guard = Guard(n, 8);
    None::<()>?;
    Some(())
}

struct Pair<'a>(Guard<'a>, Guard<'a>);

fn partial_move() {
    let mut first = 0;
    let mut second = 0;
    {
        let pair = Pair(Guard(&mut first, 1), Guard(&mut second, 2));
        let Pair(g, _) = pair;
        core::mem::forget(g);
    }
    assert!(first == 0 && second == 2);
    {
        let opt = Some(Guard(&mut first, 1));
        match opt {
            Some(_g) if false => panic!(),
            Some(g) => core::mem::drop(g),
            None => panic!()
        }
    }
    assert!(first == 1);
    for i in 0..3 {
        let _g = Guard(&mut first, 2);
        if i == 0 { continue; }
        if i == 1 { break; }
    }
    assert!(first == 5);
}
