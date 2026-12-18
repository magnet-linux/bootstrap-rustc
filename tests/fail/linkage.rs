// error: unsupported function linkage
#[linkage = "weak"]
#[unsafe(no_mangle)]
pub extern "C" fn hook() {}
fn main() { hook(); }
