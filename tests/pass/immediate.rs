fn write(p: &mut (u64, u64, u64)) {
    *p = (0x7fff_ffff, 0x8000_0000, 0xffff_ffff_8000_0000);
}
fn forward(p: &mut (u64, u64, u64)) {
    write(&mut *p);
    p.0 = 0xffff_ffff;
}
fn main() {
    let mut wide = (0, 0, 0);
    write(&mut wide);
    assert!(wide.0 == 2147483647);
    forward(&mut wide);
    assert!(wide.0 == 4294967295);
    assert!(wide.1 == 2147483648);
    assert!(wide.2 == 18446744071562067968);
    let small = (255u8, 65535u16, 4294967295u32);
    assert!(small.0 == !0 && small.1 == !0 && small.2 == !0);
}
