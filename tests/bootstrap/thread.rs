trait Callback {
    fn increment(&mut self, n: u32);
}
impl Callback for u32 {
    fn increment(&mut self, n: u32) { *self += n; }
}
fn run(callback: &mut (dyn Callback + Send)) {
    std::thread::scope(|s| {
        s.spawn(|| callback.increment(12)).join().unwrap();
    });
}
fn main() {
    let mut value = 30u32;
    run(&mut value);
    assert!(value == 42);
}
