fn main() {
    assert!(crc32fast::hash(b"123456789") == 0xcbf43926);
    let mut bytes = [0u8; 256];
    for i in 0..bytes.len() { bytes[i] = i as u8; }
    assert!(crc32fast::hash(&bytes) == 0x29058c73);
}
