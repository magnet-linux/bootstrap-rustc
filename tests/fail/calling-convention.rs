// error: unsupported calling convention 'win64'
unsafe extern "win64" {
    fn f(x: u32) -> u32;
}
fn main() {
    unsafe { f(1); }
}
