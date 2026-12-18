#[unsafe(no_mangle)]
pub extern "C" fn double(x: i64) -> i64 { 2 * x }

unsafe extern "C" {
    #[link_name = "double"]
    fn foreign(x: i64) -> i64;
}
fn main() {
    assert!(unsafe { foreign(21) } == 42);
}
