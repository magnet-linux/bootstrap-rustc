macro_rules! twice { ($x:expr) => {{ let n = 2; n * $x }} }
macro_rules! functions {
    ($($name:ident : $ty:ty = $val:expr;)+) => {
        $(fn $name() -> $ty { $val })+
    };
}
functions! {
    a: i32 = 20;
    b: u32 = 41;
}
fn main() {
    let n = 1;
    assert!(twice!(a() + n) == 42);
    assert!(b() == 41);
}
