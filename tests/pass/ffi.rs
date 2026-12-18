unsafe extern "C" {
    fn strlen(s: *const u8) -> usize;
    fn abs(x: i32) -> i32;
}
fn main() {
    unsafe {
        assert!(strlen(&b"hello\0"[0]) == 5);
        assert!(abs(-123) == 123);
    }
}
