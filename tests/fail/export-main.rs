// error: duplicate exported symbol 'main'
#[unsafe(export_name = "main")]
pub extern "C" fn entry() {}

fn main() {}
