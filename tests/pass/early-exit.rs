#![allow(unreachable_code)]

fn pair(n: i32) -> (i32, i32) { (n, n) }
fn array(n: i32) -> [i32; 1] { [n] }

fn exit(n: i32) -> i32 {
    match n {
        0 => { let _ = (return 10) as u8; }
        1 => { let _ = pair(return 11).0; }
        2 => { let _ = array(return 12)[0]; }
        3 => { if return 13 {} }
        4 if return 14 => {}
        5 => { let (a, _) = pair(return 15); return a; }
        _ => {}
    }
    0
}

fn main() {
    let mut n = 0;
    while n < 6 {
        assert!(exit(n) == 10 + n);
        n += 1;
    }
    assert!(exit(n) == 0);
}
