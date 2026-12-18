fn byte(ptr: *const u8) -> u8 { unsafe { *ptr } }
fn main() {
    let x = 0x1234u16;
    let p = &x as *const u16;
    let q = p as *const _;
    assert!(byte(q) == 0x34);
    assert!(p as *const _ as usize == p as usize);
}
