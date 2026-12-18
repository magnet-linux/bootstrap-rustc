fn rotate(mut a: i32, mut b: i32, mut c: i32, n: i32) -> i32 {
    let mut i = 0;
    let mut total = 0;
    while i < n {
        let saved = a;
        a = b;
        b = c;
        c = saved;
        i += 1;
        if i == 3 { continue; }
        let delta = if a > b { a - b } else { b - a };
        total += delta;
        if total > 20 { break; }
    }
    a * 10000 + b * 1000 + c * 100 + total
}

fn main() {
    assert!(rotate(2, 5, 9, 0) == 25900);
    assert!(rotate(2, 5, 9, 1) == 59204);
    assert!(rotate(2, 5, 9, 3) == 25911);
    assert!(rotate(2, 5, 9, 12) == 92522);
}
