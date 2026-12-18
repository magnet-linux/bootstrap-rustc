#![no_std]
#![allow(unreachable_code)]

fn early() -> i32 {
    let _args = format_args!("{:?}", return 42);
    0
}

fn main() {
    assert!(true, "{:?}", panic!());
    assert_eq!(early(), 42, "{:?}", panic!());
}
