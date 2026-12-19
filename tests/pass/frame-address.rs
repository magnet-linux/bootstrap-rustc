struct Big(u64, u64, u64, u64);

fn read(x: &u64) -> u64 {
    let other = 7;
    let p = &other;
    *x + *p
}

// The callee still needs this frame.
fn local(x: u64) -> u64 {
    read(&x)
}

fn extend(x: u64) -> Big {
    Big(x + 1, x + 2, x + 3, x + 4)
}

fn large(x: u64) -> Big {
    extend(x)
}

fn pack(a: u64, b: u64, c: u64, d: u64, e: u64, f: u64, g: u64) -> u64 {
    a + 2*b + 3*c + 4*d + 5*e + 6*f + 7*g
}

// The last argument goes on the stack.
fn many(a: u64) -> u64 {
    pack(a, 2, 3, 4, 5, 6, a + 6)
}

fn forward(a: u64) -> u64 {
    many(a)
}

fn main() {
    assert!(local(12345) == 12352);
    let x = large(9);
    assert!(x.0 + x.1 + x.2 + x.3 == 46);
    assert!(forward(1) == 140);
}
