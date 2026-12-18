// error: aborted during constant evaluation
const BAD: i32 = { panic!("error") };
fn main() { let _ = BAD; }
