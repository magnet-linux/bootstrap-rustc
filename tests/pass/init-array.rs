static mut COUNT: i32 = 0;

extern "C" fn init() {
    unsafe { COUNT += 1; }
}

#[used]
#[unsafe(link_section = ".init_array.00101")]
static START: extern "C" fn() = init;

fn main() {
    assert!(unsafe { COUNT } == 1);
}
