// error: unsupported static linkage 'weak'
#[linkage = "weak"]
static X: u8 = 1;
fn main() { assert!(X == 1); }
