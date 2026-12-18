trait Read<T: ?Sized> { fn read(self, input: &T) -> u8; }

struct Index(usize);
impl Read<[u8]> for Index {
    fn read(self, input: &[u8]) -> u8 { input[self.0] }
}

fn main() {
    assert!(Read::read(Index(1), &[33u8, 42]) == 42);
}
