// error: missing field 'x' without a default
struct S { x: i32, y: bool = false }
fn main() {
    let _ = S { .. };
}
