// error: cannot destructure 'Pair'
struct Pair { x: u8, y: u8 }
fn main() {
    let (x, y) = Pair { x: 1, y: 2 };
}
