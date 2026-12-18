#![no_std]
#![feature(offset_of_enum)]
#[derive(Copy, Clone)]
union Bytes {
    byte: u8,
    word: u32,
}

fn main() {
    let bytes = [1u8, 2, 3];
    let small: *const [u8] = &bytes[..1];
    let big: *const [u8] = &bytes;
    assert!(core::ptr::eq(big, big));
    assert!(!core::ptr::eq(small, big));
    assert!(small < big);
    assert!(0x1200u16.reverse_bits() == 0x48);
    assert!(0x81u128.reverse_bits() == 0x81u128 << 120);
    assert!(const { 3u32.reverse_bits() } == 0xc0000000u32);
    let bytes = Bytes { word: 0x12345678 };
    assert!(unsafe { bytes.clone().byte } == 0x78);
    let payload = core::mem::offset_of!(Option<u64>, Some.0);
    let opt = Some(42u64);
    unsafe {
        let addr = (&opt as *const Option<u64>).byte_add(payload);
        assert!(*(addr as *const u64) == 42);
    }
    let x = Some(10);
    assert!(x.is_some());
    assert!(x.unwrap_or(7) == 10);
    assert!(None.unwrap_or(7u16) == 7);
    let y = Some(41i64);
    let n = 5;
    assert!(*y.as_ref().unwrap_or(&n) == 41);
    assert!("test".len() == 4);
    assert!([10, 20].len() == 2);
}
