#![feature(default_field_values)]
mod context {
    const LIMIT: usize = 12;
    pub struct Ctx {
        pub count: usize = LIMIT * 2,
        pub top: bool = false,
    }
}
fn main() {
    let first = context::Ctx { .. };
    let second = context::Ctx { top: true, .. };
    assert!(first.count == 24 && !first.top);
    assert!(second.count == 24 && second.top);
}
