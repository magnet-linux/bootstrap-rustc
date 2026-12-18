// error: unsupported calling convention 'x86-interrupt'
fn run(_callback: extern "x86-interrupt" fn()) {}
fn main() { run(f); }
fn f() {}
