fn compute(x: usize) -> usize {
    let f = |y: usize| {
        macro_rules! add { () => { x + y }; }
        let x = 100;
        let y = 200;
        add!()
    };
    f(12)
}
fn main() {
    assert!(compute(30) == 42);
}
