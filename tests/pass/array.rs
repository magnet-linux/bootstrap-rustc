fn sum(xs: &[i32], n: usize) -> i32 {
    let mut i = 0;
    let mut sum = 0;
    while i < n {
        sum += xs[i];
        i += 1;
    }
    sum
}
fn main() {
    let mut a = [10; 5];
    a[2] = 4;
    assert!(sum(&a, 5) == 44);
    assert!(sum(&[1, 2, 3], 3) == 6);
}
