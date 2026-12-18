// error: capturing closure cannot be a function pointer
fn main() {
    let n = 17u32;
    let callback: fn() -> u32 = || n;
    callback();
}
