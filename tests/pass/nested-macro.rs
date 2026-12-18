macro_rules! wrap {
    ($arg:ident) => {{
        let extra = 2;
        macro_rules! read { () => { $arg + extra }; }
        let extra = 100;
        read!()
    }}
}
macro_rules! run {
    () => {{
        let value = 40;
        wrap!(value)
    }}
}
fn main() {
    assert!(run!() == 42);
}
