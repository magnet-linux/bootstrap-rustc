const fn product(n: u64) -> u64 {
    let mut x = 1;
    let mut i = 1;
    while i <= n {
        x *= i;
        i += 1;
    }
    x
}
const N: usize = 4;
static TABLE: [u64; N] = [product(2), product(3), product(4), product(5)];
static ENTRY: &u64 = &TABLE[2];
static PAIR: (&u64, &u64) = (&TABLE[1], &TABLE[3]);
fn main() {
    assert!(*ENTRY == 24);
    assert!(*PAIR.0 == 6 && *PAIR.1 == 120);
    assert!(TABLE[0] == 2);
}
