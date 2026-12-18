fn pair(x: i32, y: i32) -> i32 {
    x * 10 + y
}

fn snapshot(mut x: i32) -> i32 {
    pair(x, { x += 1; x })
}

fn change_copy(x: i32) -> i32 {
    let mut y = x;
    y += 1;
    pair(x, y)
}

fn asm_output(x: i32) -> i32 {
    let mut y = x;
    unsafe { std::arch::asm!("inc {0:e}", inout(reg) y); }
    pair(x, y)
}

fn bump(x: &mut i32) {
    *x += 1;
}

fn check(mut x: i32) {
    let old = x;
    bump(&mut x);
    assert!(old == 3 && x == 4);

    let mut y = old;
    bump(&mut y);
    assert!(old == 3 && y == 4);
}

fn distinct(x: i32) {
    let y = x;
    assert!(&x as *const i32 != &y as *const i32);
}

fn update(a: [i32; 2]) -> i32 {
    let mut b = a;
    b[1] = b[0];
    pair(a[1], b[1])
}

fn main() {
    assert!(snapshot(3) == 34);
    assert!(change_copy(3) == 34);
    assert!(asm_output(3) == 34);
    check(3);
    distinct(5);
    assert!(update([2, 7]) == 72);

    let mut x = 0;
    let mut sum = 0;
    while x < 5 {
        let next = x + 1;
        x = next;
        if x == 3 { continue; }
        sum += next;
    }
    assert!(sum == 12);
}
