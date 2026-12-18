// error: unsupported tuple constructor in assignment
struct Pair(i32, i32);
fn main() {
    let (x, y);
    (Pair(x, y), _) = (Pair(1, 2), 3);
}
