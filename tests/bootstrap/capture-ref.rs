fn add_one(n: u32) -> u32 { n + 1 }
fn double(n: u32) -> u32 { n * 2 }

fn callbacks() -> Vec<Box<dyn Fn(u32) -> u32>> {
    const OPS: &[fn(u32) -> u32] = &[add_one, double];
    let mut result = Vec::<Box<dyn Fn(u32) -> u32>>::new();
    for op in OPS {
        result.push(Box::new(|x| op(x)));
    }
    result
}
fn main() {
    let ops = callbacks();
    assert_eq!(ops[0](41), 42);
    assert_eq!(ops[1](21), 42);
    let mut s = "old";
    let mut set = || s = "new";
    set();
    assert_eq!(s, "new");
}
