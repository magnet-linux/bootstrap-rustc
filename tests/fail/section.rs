// error: unsupported static section
#[used]
#[unsafe(link_section = ".custom")]
static X: i32 = 2;

fn main() {}
