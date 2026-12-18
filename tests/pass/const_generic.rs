const fn twice(x: usize) -> usize { x * 2 }
const N: usize = twice(3);
fn fill<const M: usize>(x: u8) -> [u8; M] { [x; M] }
fn main() {
    let a: [u8; N] = fill(5);
    let b = [true; twice(4)];
    assert!(a[5] == 5 && b[7]);
    assert!(const { twice(N) } == 12);
}
