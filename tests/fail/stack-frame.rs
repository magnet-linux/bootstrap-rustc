// error: stack frame too large
fn main() {
    let _array: [u8; 2147483634];
}
