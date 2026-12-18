fn digits(a: i64, b: i64, c: i64, d: i64, e: i64, f: i64) -> i64 {
    a + 10*b + 100*c + 1000*d + 10000*e + 100000*f
}

fn relay(op: fn(i64, i64, i64, i64, i64, i64) -> i64,
         a: i64, b: i64, c: i64, d: i64, e: i64) -> i64 {
    op(b, a, d, c, e, a)
}

fn exchange(mut a: i64, b: i64, c: i64, d: i64, e: i64, f: i64) -> i64 {
    let saved = a;
    a = digits(a, b, c, d, e, f);
    a - digits(f, e, d, c, b, saved)
}

fn main() {
    assert!(relay(digits, 1, 2, 3, 4, 5) == 153412);
    assert!(exchange(1, 2, 3, 4, 5, 6) == 530865);
}
