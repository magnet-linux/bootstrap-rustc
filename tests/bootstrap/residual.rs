#![feature(yeet_expr, try_blocks)]
#![no_std]
fn early(x: u8) -> Result<u8, u8> {
    if x == 1 {
        do yeet 7u8;
    }
    Ok(x)
}
fn main() {
    assert!(early(2) == Ok(2));
    assert!(early(1) == Err(7));
    let x: Option<u32> = try {
        if true { do yeet; }
        5
    };
    assert!(x.is_none());
}
