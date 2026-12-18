// error: unsupported or conflicting assembly register 'r12'
fn main() {
    unsafe { std::arch::asm!("", out("r12") _); }
}
