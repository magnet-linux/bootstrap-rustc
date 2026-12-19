use std::panic;

fn main() {
    panic::set_hook(Box::new(|_| {}));
    let error = panic::catch_unwind(|| panic!("caught")).unwrap_err();
    assert_eq!(error.downcast_ref::<&str>(), Some(&"caught"));
}
