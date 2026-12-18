use std::process::ExitCode;

fn main() -> ExitCode {
    let arg = std::env::args().nth(1).unwrap();
    let padded = format!("{text:\0<width$}", text = "a", width = 3);
    assert!(padded.as_bytes() == b"a\0\0");
    println!("{} {}", arg, 42);
    ExitCode::SUCCESS
}
