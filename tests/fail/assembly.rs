// error: unsupported assembly option
fn main() { unsafe { asm!("nop", options(raw)); } }
