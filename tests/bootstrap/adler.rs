#![no_std]
fn main() {
    let mut bytes = [0u8; 1024];
    let mut a = 1u32;
    let mut b = 0u32;
    for i in 0..bytes.len() {
        bytes[i] = i as u8;
        a = (a + bytes[i] as u32) % 65521;
        b = (b + a) % 65521;
    }
    let mut hash = simd_adler32::Adler32::new();
    hash.write(&bytes);
    assert!(hash.finish() == (b << 16) | a);
}
