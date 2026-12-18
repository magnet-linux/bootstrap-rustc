// error: unsupported literal in concat!
fn main() {
    let _ = concat!("foo", b"bar");
}
