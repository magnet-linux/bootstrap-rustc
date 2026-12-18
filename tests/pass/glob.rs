mod unrelated { pub struct Token; }
mod first {
    use crate::unrelated::Token;
    pub fn count(_: Token) -> usize { 1 }
}
mod second {
    pub struct Token(pub usize);
}
mod combined {
    pub use crate::first::*;
    pub use crate::second::*;
}
fn main() {
    let value = combined::Token(12);
    assert!(value.0 + combined::count(unrelated::Token) == 13);
}
