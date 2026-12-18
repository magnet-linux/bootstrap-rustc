// Ten live inputs, stack arguments, a call with reordered arguments, and
// local values live on both sides of a clobber of the caller-saved registers.
fn digits(a: u64, b: u64, c: u64, d: u64, e: u64, f: u64, g: u64, h: u64) -> u64 {
    a + b*10 + c*100 + d*1000 + e*10000 + f*100000 + g*1000000 + h*10000000
}

fn combine(a: u64, b: u64, c: u64, d: u64, e: u64, f: u64, g: u64, h: u64,
           i: u64, j: u64) -> u64 {
    let first = digits(h, g, f, e, d, c, b, a);
    unsafe {
        std::arch::asm!(
            "xor edi, edi", "xor esi, esi", "xor r8d, r8d",
            "xor r9d, r9d", "xor r10d, r10d",
            out("rdi") _, out("rsi") _, out("r8") _, out("r9") _, out("r10") _,
            options(nostack, nomem)
        );
    }
    first + digits(e, c, a, d, b, h, f, g) + i * 100000000 + j
}

fn main() {
    assert!(combine(1, 2, 3, 4, 5, 6, 7, 8, 9, 10) == 989169823);
}
